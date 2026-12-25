# Blacksmith/Makefile
# Clean, self-contained, zero-wayback build for Parallel In-Process Blacksmith C2.
#
# Libraries produced under build/:
#   libbs_bellows.a      Standalone pure-C23 Darwin/macOS OS, host-memory & IOSurface owner (zero Metal)
#   libbs_core.a         Standalone reusable pure-C23 Metal 4 HAL (zero Forge/Wine coupling)
#   libbs_window.a       Standalone Thread-0 AppKit / CAMetalLayer shell (zero Metal/Forge coupling)
#   libbs_forge.a        Pure-C23 Forge host + P-core async worker pool + 8 direct doorways
#   libbs_smelter.a      Guest-/Metal-blind neutral shader -> AIR 2.8/2.9 Spine compiler
#   libbs_tongs.a        Tier-2 descriptor heap & per-stream ArgumentTable Spine engine
#   libbs_anvil.a        TBDR render graph & sole GPU timeline Spine owner
#   libbs_casts.a        Optional scene passes plugged strictly onto Anvil (anvil_cast_contract)
#   libbs_ingress.a      Forge Runtime & Composition Root (bs_forge_ingress + bs_gdi_window_host)
#   bs_forge_ingress.so  Native macOS ARM64 Wine UnixLib (__wine_unix_call_funcs[])
#   bs_forge_ingress.dll Thin x86_64 PE bridge DLL (when x86_64-w64-mingw32-gcc is present)

CC               := clang
CXX              := clang++
SWIFTC           := swiftc
AR               := ar
BS_WORKSPACE_ROOT ?= $(abspath $(CURDIR)/..)
HOMEBREW_PREFIX  ?= $(or $(shell brew --prefix 2>/dev/null),/opt/homebrew)
LLVM_MINGW_BIN   ?= $(firstword $(wildcard $(BS_WORKSPACE_ROOT)/deps/llvm-mingw-*/llvm-mingw-*/bin $(BS_WORKSPACE_ROOT)/downloads/llvm-mingw-*/llvm-mingw-*/bin))
MINGW64          := $(or $(shell command -v x86_64-w64-mingw32-gcc 2>/dev/null),$(wildcard $(HOMEBREW_PREFIX)/bin/x86_64-w64-mingw32-gcc),$(wildcard $(LLVM_MINGW_BIN)/x86_64-w64-mingw32-gcc))
MINGW64_NM       := $(or $(shell command -v x86_64-w64-mingw32-nm 2>/dev/null),$(wildcard $(HOMEBREW_PREFIX)/bin/x86_64-w64-mingw32-nm),$(wildcard $(LLVM_MINGW_BIN)/x86_64-w64-mingw32-nm))
MINGW32          := $(or $(wildcard $(LLVM_MINGW_BIN)/i686-w64-mingw32-gcc),$(shell command -v i686-w64-mingw32-gcc 2>/dev/null))
MINGW32_NM       := $(or $(wildcard $(LLVM_MINGW_BIN)/i686-w64-mingw32-nm),$(shell command -v i686-w64-mingw32-nm 2>/dev/null))
MINGW_ARM64EC    := $(or $(wildcard $(LLVM_MINGW_BIN)/arm64ec-w64-mingw32-gcc),$(shell command -v arm64ec-w64-mingw32-gcc 2>/dev/null))
MINGW_ARM64EC_NM := $(or $(wildcard $(LLVM_MINGW_BIN)/arm64ec-w64-mingw32-nm),$(shell command -v arm64ec-w64-mingw32-nm 2>/dev/null))
MINGW_ARM64EC_OBJDUMP := $(or $(wildcard $(LLVM_MINGW_BIN)/arm64ec-w64-mingw32-objdump),$(shell command -v arm64ec-w64-mingw32-objdump 2>/dev/null))
VK_INC           ?= -I$(HOMEBREW_PREFIX)/include
VULKAN_SDK_ROOT  ?= $(lastword $(sort $(wildcard $(HOME)/VulkanSDK/*/macOS)))
VK_ICD_INC       := $(if $(wildcard $(VULKAN_SDK_ROOT)/include/vulkan/vk_icd.h),-I$(VULKAN_SDK_ROOT)/include,$(VK_INC))
SPIRV_VAL        := $(or $(wildcard $(VULKAN_SDK_ROOT)/bin/spirv-val),$(shell command -v spirv-val 2>/dev/null),$(wildcard $(HOMEBREW_PREFIX)/bin/spirv-val))
WINE_APP_ROOT    ?= ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/lib/wine

BUILD   := build
OBJ     := $(BUILD)/obj
GEN     := $(BUILD)/gen
TBIN    := $(BUILD)/tests

METAL       := xcrun metal
METALLIB    := xcrun metallib
METALFLAGS  := -std=metal3.2 -Wall -Wextra -Werror
METAL4FLAGS := -std=metal4.0 -fmetal-enable-logging -Wall -Wextra -Werror

CFLAGS_STRICT   := -arch arm64 -O2 -std=c23 -fno-builtin -Wall -Wextra -Werror
CFLAGS_OBJ      := $(CFLAGS_STRICT) -MMD -MP
CFLAGS_PE       := -O2 -std=c23 -fno-builtin -Wall -Wextra -Werror
CFLAGS_PE_OBJ   := $(CFLAGS_PE) -MMD -MP
CXXFLAGS_MIR    := -arch arm64 -O2 -std=c++20 -fno-builtin -Wall -Wextra -Werror -DBS_OSX_DEPLOYMENT_MAJOR=26
CXXFLAGS_OBJ    := $(CXXFLAGS_MIR) -MMD -MP
OBJCXXFLAGS     := -arch arm64 -O2 -std=c++20 -fobjc-arc -fno-builtin -Wall -Wextra -Werror
OBJCFLAGS_CORE  := -arch arm64 -O2 -std=c23 -fno-objc-arc -fno-builtin -Wall -Wextra -Werror -MMD -MP
SWIFTFLAGS_WIN  := -O -parse-as-library -warnings-as-errors -target arm64-apple-macos26.0 -Xcc -fmodule-map-file=window/src/module.modulemap -Iwindow/include -Iwindow/src -Ibellows/contract -Iabi

FW_CORE   := -framework Foundation -framework Metal -framework MetalFX -framework QuartzCore -framework CoreGraphics -framework IOSurface -lz
FW_WINDOW := -framework AppKit -framework QuartzCore -framework CoreFoundation -framework CoreGraphics -framework CoreText -framework IOSurface -framework GameController -framework CoreHaptics
FW_ALL    := $(FW_CORE) -framework AppKit -framework CoreFoundation -framework CoreText -framework GameController -framework CoreHaptics -framework AudioToolbox

# ---- Strict Narrow Per-Target Include Sets (compile-time encapsulation!) ----
INC_ABI             := -Iabi
INC_BELLOWS         := -Ibellows/contract $(INC_ABI)
INC_NIBBLER         := -Inibbler/contract $(INC_BELLOWS)
INC_CORE_CONTRACT   := -Icore/contract $(INC_ABI)
INC_CORE            := -Icore/include $(INC_CORE_CONTRACT) $(INC_NIBBLER)
INC_WINDOW          := -Iwindow/include $(INC_BELLOWS)
INC_FORGE           := -Iforge/contract -Iforge/include $(INC_CORE)

INC_SMELTER         := -Ismelter/contract -Ismelter/src $(INC_NIBBLER)
INC_SMELTER_PUB     := -Ismelter/contract $(INC_CORE)
INC_SMELTER_PURE    := -Ismelter/contract $(INC_NIBBLER)
INC_TONGS           := -Itongs/contract -Icore/contract -Icore/include $(INC_NIBBLER)
INC_TONGS_PUB       := -Itongs/contract $(INC_FORGE)
INC_ANVIL           := -Ianvil/contract -Icore/contract -Icore/include $(INC_NIBBLER)
INC_ANVIL_PUB       := -Ianvil/contract $(INC_FORGE)
INC_CASTS           := -Icasts/contract -Ianvil/contract $(INC_NIBBLER)
INC_CASTS_PUB       := -Icasts/contract -Ianvil/contract $(INC_FORGE)
INC_SHOPKEEP_RUNNER := -Ishopkeep/runner/include $(INC_BELLOWS)
INC_FORGE_HOST      := -Ishopkeep/host/include -Ishopkeep/runner/include -Ianvil/contract -Ismelter/contract $(INC_FORGE) $(INC_WINDOW)
INC_FORGE_GDI_HOST  := -Ishopkeep/ingress/include $(INC_FORGE) $(INC_WINDOW)
INC_FORGE_INGRESS   := \
	-Ishopkeep/ingress/include \
	-Ishopkeep/host/include \
	-Ianvil/contract \
	-Ismelter/contract \
	$(INC_FORGE) $(INC_WINDOW)

INC_WINE_UNIXLIB    := -Iwine/include -Ishopkeep/ingress/include $(INC_BELLOWS)
INC_WINEDRV         := -Iwine/include -Ishopkeep/ingress/include $(INC_BELLOWS)
INC_PE_VK           := -Iwine/include -Iwine/vk_pe -Ishopkeep/ingress/include $(INC_BELLOWS) $(VK_INC)
INC_VK_ICD          := -Iwine/vk_pe -Ishopkeep/ingress/include $(INC_BELLOWS) $(VK_ICD_INC)

# ---- 0.25 Standalone Pure-C23 Bellows OS, Host-Memory & IOSurface Owner (zero Metal) ----
BELLOWS_SRCS := bellows/src/bs_bellows_lock.c bellows/src/bs_bellows_futex.c bellows/src/bs_bellows_hash.c \
                bellows/src/bs_bellows_mem_host.c bellows/src/bs_bellows_iosurface.c bellows/src/bs_bellows_mem_scratch.c \
                bellows/src/bs_bellows_os_sys.c bellows/src/bs_bellows_os_fs.c bellows/src/bs_bellows_ipc.c \
                bellows/src/bs_bellows_audio.c bellows/src/bs_bellows_compress.c
BELLOWS_OBJS := $(patsubst bellows/src/%.c,$(OBJ)/bellows_%.o,$(BELLOWS_SRCS))
LIB_BELLOWS  := $(BUILD)/libbs_bellows.a

# ---- 0.5 Standalone Pure-C23 BS_NIBBLER Observability & Logging Engine ----
NIBBLER_SRCS := nibbler/src/bs_nibbler_match.c nibbler/src/bs_nibbler_archive.c nibbler/src/bs_nibbler_emit.c \
                nibbler/src/bs_nibbler_analyze.c nibbler/src/bs_nibbler_ring.c
NIBBLER_OBJS := $(patsubst nibbler/src/%.c,$(OBJ)/nib_%.o,$(NIBBLER_SRCS))
LIB_NIBBLER  := $(BUILD)/libbs_nibbler.a

# ---- 1. Standalone Metal 4 Core (bs_core + 6 Metal 4 Lanes) ----
CORE_C_SRCS := core/src/bs_core_sync_pool.c core/src/bs_core_command_diag.c core/src/bs_core_polish_math.c core/src/bs_core_display_decode.c
CORE_POLISH_SRCS := core/polish/bs_core_polish_pfx_heap.c \
                    core/polish/bs_core_polish_pfx_lane2.c core/polish/bs_core_polish_pfx_takeover.c \
                    core/polish/bs_core_polish_pfx_config.c core/polish/bs_core_polish_pfx.c
CORE_M_SRCS := core/src/bs_core.m \
               core/src/bs_core_sync.m core/src/bs_core_sync_profiler.m \
               core/src/bs_core_resource_formats.m core/src/bs_core_resource_slots.m \
               core/src/bs_core_resource_heap.m core/src/bs_core_resource_rt.m core/src/bs_core_resource_io.m \
               core/src/bs_core_resource_assets.m core/src/bs_core_resource_mem.m core/src/bs_core_resource_ml.m core/src/bs_core_resource.m \
               core/src/bs_core_shader_reflect.m core/src/bs_core_shader_ring.m \
               core/src/bs_core_shader_build.m core/src/bs_core_shader_flush.m core/src/bs_core_shader_jobs.m \
               core/src/bs_core_shader_slots.m core/src/bs_core_shader_ext.m core/src/bs_core_shader_pool.m core/src/bs_core_shader.m \
               core/src/bs_core_command_icb.m core/src/bs_core_command_enc.m \
               core/src/bs_core_command_bind.m core/src/bs_core_command_pass.m \
               core/src/bs_core_command_draw.m core/src/bs_core_command_compute.m core/src/bs_core_command.m \
               core/src/bs_core_polish.m \
               core/src/bs_core_display_inspect.m core/src/bs_core_display_flip.m \
               core/src/bs_core_display_commit.m core/src/bs_core_display.m
CORE_AIR_SHADERS := core/shaders/bs_core_display_flip.metal \
                    core/shaders/bs_core_command_icb.metal \
                    core/shaders/bs_core_command_icb_did.metal \
                    core/shaders/bs_core_polish_pfx_lane1.metal \
                    core/shaders/bs_core_polish_pfx_util.metal \
                    core/shaders/bs_core_polish_pfx_lane2.metal \
                    core/shaders/bs_core_polish_pfx_pyr.metal
CORE_AIR_OBJS := $(patsubst core/shaders/%.metal,$(OBJ)/core_%_air.o,$(CORE_AIR_SHADERS))
CORE_POLISH_OBJS := $(patsubst core/polish/%.c,$(OBJ)/core_%.o,$(CORE_POLISH_SRCS))
CORE_C_OBJS := $(patsubst core/src/%.c,$(OBJ)/core_%.o,$(CORE_C_SRCS)) $(CORE_POLISH_OBJS) $(CORE_AIR_OBJS)
CORE_M_OBJS := $(patsubst core/src/%.m,$(OBJ)/core_%.o,$(CORE_M_SRCS))
LIB_CORE  := $(BUILD)/libbs_core.a
LIB_MEM_HOST      := $(BUILD)/libbs_mem_host.a
LIB_MEM_HOST_PE   := $(BUILD)/libbs_mem_host_pe.a
LIB_MEM_HOST_PE32 := $(BUILD)/libbs_mem_host_pe32.a

# ---- 2. Standalone Thread-0 Window (bs_window + bs_surface_window) ----
WIN_OBJS  := $(OBJ)/bs_window_common.o $(OBJ)/bs_window_raw_mouse.o $(OBJ)/bs_window_gamepad.o $(OBJ)/bs_window_hud.o $(OBJ)/bs_window_overlay.o $(OBJ)/bs_window.o $(OBJ)/bs_window_surface.o
LIB_WIN   := $(BUILD)/libbs_window.a

# ---- 3. Forge Host (bs_forge) ----
FORGE_SRCS := forge/src/bs_forge_host.c forge/src/bs_forge_caps.c forge/src/bs_forge_env.c forge/src/bs_forge_async.c forge/src/bs_forge_profile.c forge/src/bs_forge_temper.c forge/src/bs_forge_core_contracts.c forge/src/bs_forge_contracts.c forge/src/bs_forge_cast_contracts.c forge/src/bs_forge_audio_contracts.c
FORGE_OBJS := $(patsubst forge/src/%.c,$(OBJ)/forge_%.o,$(FORGE_SRCS))
LIB_FORGE  := $(BUILD)/libbs_forge.a

# ---- 3.5 Standalone Smelter (Spine — guest-/Metal-blind shader compiler -> AIR 2.8/2.9) ----
SMELTER_SRCS := \
	smelter/src/bs_smelter_bitcode.cpp \
	smelter/src/bs_smelter_bitstream.cpp \
	smelter/src/bs_smelter_ops.cpp \
	smelter/src/bs_smelter_metallib.cpp \
	smelter/src/bs_smelter_verify.cpp \
	smelter/src/bs_smelter_cfg_clean.cpp \
	smelter/src/bs_smelter_dom_ssa.cpp \
	smelter/src/bs_smelter_opt_scalar.cpp \
	smelter/src/bs_smelter_opt_agx.cpp \
	smelter/src/bs_smelter_link_opt.cpp \
	smelter/src/bs_smelter_utils_air.cpp \
	smelter/src/bs_smelter_utils_expand.cpp \
	smelter/src/bs_smelter_backend.cpp
SMELTER_OBJS := $(patsubst smelter/src/%.cpp,$(OBJ)/smelter_%.o,$(SMELTER_SRCS))
LIB_SMELTER  := $(BUILD)/libbs_smelter.a

# ---- 3.5b Standalone Tongs (Spine — Tier-2 descriptor heap & argument-table packing) ----
TONGS_SRCS   := tongs/src/bs_tongs.c
TONGS_OBJS   := $(OBJ)/tongs_bs_tongs.o
LIB_TONGS    := $(BUILD)/libbs_tongs.a

# ---- 3.5c Standalone Anvil (Spine — TBDR render graph & sole GPU timeline owner) ----
ANVIL_SRCS   := anvil/src/bs_anvil.c anvil/src/bs_anvil_tex_policy.c anvil/src/bs_anvil_heap.c anvil/src/bs_anvil_fusion.c anvil/src/bs_anvil_hsr.c anvil/src/bs_anvil_upload.c anvil/src/bs_anvil_stream.c
ANVIL_OBJS   := $(OBJ)/anvil_bs_anvil.o $(OBJ)/anvil_bs_anvil_tex_policy.o $(OBJ)/anvil_bs_anvil_heap.o $(OBJ)/anvil_bs_anvil_fusion.o $(OBJ)/anvil_bs_anvil_hsr.o $(OBJ)/anvil_bs_anvil_upload.o $(OBJ)/anvil_bs_anvil_stream.o
LIB_ANVIL    := $(BUILD)/libbs_anvil.a

# ---- 3.5d Standalone Casts (Optional scene passes plugged strictly onto Anvil) ----
CASTS_SRCS      := casts/src/bs_cast_vol.c
CASTS_OBJS      := $(OBJ)/casts_bs_cast_vol.o
CAST_PLUGIN_OBJ := $(OBJ)/casts_bs_cast_vol_plugin.o
CAST_ENTRY_OBJS := $(OBJ)/c_entry_vol.o
LIB_CASTS       := $(BUILD)/libbs_casts.a
CAST_DYLIB_DIR  := $(BUILD)/casts
CAST_DYLIBS     := $(CAST_DYLIB_DIR)/vol.bsmith

# Optional external Patron bundle paths (Patrons live in independent git repos outside Blacksmith)
PATRONS_STAGE_DIR      ?=
BLACKSMITH_PATRONS_DIR ?=

# ---- 5a. Wine/Vulkan-Free Forge Host Composition Root (bs_host + bs_host_hud + bs_host_plugin) ----
BS_VER_STRING      := $(shell awk '$$2=="BS_VER_STRING"{print $$3}' abi/bs_abi_version.h | tr -d '"')
BS_ABI_GEN         := $(shell awk '$$2=="BS_ABI_GEN"{print $$3}' abi/bs_abi_version.h | tr -d 'uU')
BS_VER_FEATURE     := $(shell awk '$$2=="BS_VER_FEATURE"{print $$3}' abi/bs_abi_version.h | tr -d 'uU')
BS_VER_FIX         := $(shell awk '$$2=="BS_VER_FIX"{print $$3}' abi/bs_abi_version.h | tr -d 'uU')
BS_MACHO_F         := $(shell f=$(BS_VER_FEATURE); [ "$$f" -gt 255 ] && echo 255 || echo "$$f")
BS_MACHO_P         := $(shell p=$(BS_VER_FIX); [ "$$p" -gt 255 ] && echo 255 || echo "$$p")
BS_MACHO_CUR_VER   := $(BS_ABI_GEN).$(BS_MACHO_F).$(BS_MACHO_P)
BS_MACHO_COMPAT    := $(BS_ABI_GEN).0.0
BS_DYLIB_VER_LD := -Wl,-current_version,$(BS_MACHO_CUR_VER) -Wl,-compatibility_version,$(BS_MACHO_COMPAT)

HOST_OBJS      := $(OBJ)/bs_shopkeep_config.o $(OBJ)/bs_shopkeep_policy.o $(OBJ)/bs_shopkeep_hotkeys.o $(OBJ)/bs_shopkeep_version.o $(OBJ)/bs_shopkeep_patron_manifest.o $(OBJ)/bs_shopkeep_host_hud.o $(OBJ)/bs_shopkeep_host_policy.o $(OBJ)/bs_shopkeep_host_plugin.o $(OBJ)/bs_shopkeep_host_postfx.o $(OBJ)/bs_shopkeep_host_selftest_ui.o $(OBJ)/bs_shopkeep_host_selftest_hud.o $(OBJ)/bs_shopkeep_host_selftest.o $(OBJ)/bs_shopkeep_host.o
LIB_HOST       := $(BUILD)/libbs_host.a
LIB_HOST_DYLIB := $(BUILD)/blacksmith.bsmith
SDK_PAYLOAD_DIR := $(BUILD)/sdk-payload
RUNTIME_DIR    := $(BUILD)/runtime
RUNTIME_PREFIX ?= $(HOME)/Library/Application Support/Blacksmith/Runtime
DESTDIR        ?=
RELEASE_DIR    ?= $(BS_WORKSPACE_ROOT)/Release Build
SDK_PUB_HDRS   := \
	abi/bs_abi_handles.h abi/bs_abi_pass_sig.h abi/bs_abi_binding.h abi/bs_abi_formats.h \
	abi/bs_abi_display_metrics.h abi/bs_abi_display_cmd_wire.h abi/bs_abi_display_state_wire.h \
	abi/bs_abi_hud_snapshot.h abi/bs_abi_polish_types.h abi/bs_abi_window_types.h abi/bs_abi_gpu_wire.h \
	abi/bs_abi_ingress_wire.h abi/bs_abi_vk_wire.h abi/bs_abi_patron_services.h abi/bs_abi_temper.h abi/bs_abi_guest_rpc.h abi/bs_abi_version.h abi/bs_abi_config.h abi/bs_abi_selftest.h \
	core/include/bs_core.h core/include/bs_core_abi.h \
	bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_futex.h bellows/contract/bs_bellows_lock.h \
	bellows/contract/bs_bellows_hash.h bellows/contract/bs_bellows_iosurface.h bellows/contract/bs_bellows_mem_scratch.h \
	bellows/contract/bs_bellows_os.h bellows/contract/bs_bellows_ipc.h bellows/contract/bs_bellows_audio.h \
	nibbler/contract/bs_nibbler.h nibbler/contract/bs_nibbler_contract.h \
	window/include/bs_window.h window/include/bs_window_overlay.h \
	forge/include/bs_forge.h forge/contract/bs_forge_services_contract.h \
	forge/contract/bs_forge_runtime_contract.h \
	forge/contract/bs_forge_shader_contract.h forge/contract/bs_forge_pso_contract.h \
	forge/contract/bs_forge_binding_contract.h forge/contract/bs_forge_frame_contract.h \
	forge/contract/bs_forge_sync_contract.h forge/contract/bs_forge_display_contract.h \
	forge/contract/bs_forge_polish_contract.h \
	forge/contract/bs_forge_resource_contract.h \
	forge/contract/bs_forge_window_contract.h forge/contract/bs_forge_audio_contract.h \
	forge/contract/bs_forge_temper_contract.h forge/contract/bs_forge_config_contract.h \
	shopkeep/host/include/bs_shopkeep_host.h \
	shopkeep/runner/include/bs_shopkeep_config.h \
	shopkeep/runner/include/bs_shopkeep_patron_manifest.h \
	shopkeep/runner/include/bs_shopkeep_policy.h \
	shopkeep/runner/include/bs_shopkeep_hotkeys.h \
	shopkeep/runner/include/bs_shopkeep_version.h \
	anvil/contract/bs_anvil.h \
	anvil/contract/bs_anvil_cast_contract.h \
	tongs/contract/bs_tongs.h \
	smelter/contract/bs_smelter.h \
	casts/contract/bs_cast_vol.h
SDK_CPP_HDRS   := \
	bellows/contract/bs_bellows_mem_cpp.hpp \
	smelter/contract/bs_smelter_ops_cpp.hpp

# ---- 5b. Forge Runtime & Composition Root (Ingress + GDI Window Host) ----
INGRESS_OBJS := $(OBJ)/bs_shopkeep_gdi_window.o $(OBJ)/bs_shopkeep_ingress.o
LIB_INGRESS  := $(BUILD)/libbs_ingress.a

# ---- 5c. Shopkeep Pre-Launch Runner, Policy, PE Probe, Reg & Shelf Engine ----
RUNNER_OBJS         := $(OBJ)/bs_shopkeep_config.o $(OBJ)/bs_shopkeep_policy.o $(OBJ)/bs_shopkeep_hotkeys.o $(OBJ)/bs_shopkeep_version.o $(OBJ)/bs_shopkeep_patron_manifest.o $(OBJ)/bs_shopkeep_pe_probe.o $(OBJ)/bs_shopkeep_cap_check.o $(OBJ)/bs_shopkeep_shelf_parse.o $(OBJ)/bs_shopkeep_shelf_ops.o $(OBJ)/bs_shopkeep_shelf_patrons.o $(OBJ)/bs_shopkeep_shelf.o $(OBJ)/bs_shopkeep_reg.o $(OBJ)/bs_shopkeep_runner_env.o $(OBJ)/bs_shopkeep_runner_profile.o $(OBJ)/bs_shopkeep_runner_stage.o $(OBJ)/bs_shopkeep_runner.o
LIB_SHOPKEEP_RUNNER := $(BUILD)/libbs_shopkeep_runner.a
RUNNER_CLI          := $(BUILD)/bs_shopkeep_runner

# ---- 6. Wine UnixLib (.so) & Thin PE Bridges + ARM64EC vulkan-1.dll + wineblacksmith.so ----
WINE_SO          := $(BUILD)/bs_forge_ingress.so
WINE_DRV_SO      := wine/drv/aarch64-unix/wineblacksmith.so
WINE_DRV_OBJS    := $(OBJ)/bs_drv_display.o $(OBJ)/bs_drv_gdi_bridge.o $(OBJ)/bs_drv_input.o $(OBJ)/wineblacksmith_unix.o
LIB_MSYNC        := $(BUILD)/libbs_darwin_msync.a
WINE_SRC_INC     ?= $(firstword $(wildcard $(BS_WORKSPACE_ROOT)/deps/wine-11.23-patched/include $(BS_WORKSPACE_ROOT)/deps/wine-11.23/wine-11.23/include))
WINE_BLD_INC     ?= $(BS_WORKSPACE_ROOT)/deps/wine-11.23-patched-build/include
CFLAGS_WINEDRV   := -arch arm64 -O2 -std=c23 -fno-builtin -fPIC -fvisibility=hidden -DWINE_UNIX_LIB -D__WINESRC__ -Wall -Wextra -Werror -MMD -MP \
                    $(if $(WINE_BLD_INC),-I$(WINE_BLD_INC)) $(if $(WINE_SRC_INC),-I$(WINE_SRC_INC)) $(INC_WINEDRV)
WINE_DLL         := $(BUILD)/bs_forge_ingress.dll
WINE_VK_DLL      := $(BUILD)/vulkan-1.dll
WINE_EC_DIR      := $(BUILD)/arm64ec
WINE_EC_DLL      := $(WINE_EC_DIR)/bs_forge_ingress.dll
WINE_EC_VK_DLL   := $(WINE_EC_DIR)/vulkan-1.dll
WINE_I386_DIR    := $(BUILD)/i386
WINE_I386_DLL    := $(WINE_I386_DIR)/bs_forge_ingress.dll
WINE_I386_VK_DLL := $(WINE_I386_DIR)/vulkan-1.dll
DISP_SEED        := $(BUILD)/bs_display_seed

# ---- 7. Native macOS Khronos Vulkan 1.4 ICD & Engine-Free Borrowed Frontend ----
VK_ICD_DYLIB     := $(BUILD)/blacksmith_vk_icd.bsmith
VK_ICD_JSON      := $(BUILD)/blacksmith_icd.json
VK_KHRONOS_DYLIB := $(BUILD)/blacksmith_vk_khronos.bsmith
WINE_VK_OBJS     := $(OBJ)/pe_bs_bellows_mem_host.o $(OBJ)/pe_os_win32.o $(OBJ)/pe_transport_win32.o $(OBJ)/pe_wsi_win32.o $(OBJ)/pe_ingress_client.o $(OBJ)/pe_vulkan_pnext.o $(OBJ)/pe_vulkan_fe.o $(OBJ)/pe_vulkan_resources.o $(OBJ)/pe_vulkan_desc.o $(OBJ)/pe_vulkan_pipeline.o $(OBJ)/pe_vulkan_cmdbuf.o $(OBJ)/pe_vulkan_sync.o $(OBJ)/pe_vulkan_v14.o $(OBJ)/pe_vulkan_rt_ext.o $(OBJ)/pe_vulkan_debug.o $(OBJ)/pe_vulkan_wsi_win32.o $(OBJ)/pe_vulkan_procaddr.o
WINE_EC_VK_OBJS  := $(OBJ)/ec_bs_bellows_mem_host.o $(OBJ)/ec_os_win32.o $(OBJ)/ec_transport_win32.o $(OBJ)/ec_wsi_win32.o $(OBJ)/ec_ingress_client.o $(OBJ)/ec_vulkan_pnext.o $(OBJ)/ec_vulkan_fe.o $(OBJ)/ec_vulkan_resources.o $(OBJ)/ec_vulkan_desc.o $(OBJ)/ec_vulkan_pipeline.o $(OBJ)/ec_vulkan_cmdbuf.o $(OBJ)/ec_vulkan_sync.o $(OBJ)/ec_vulkan_v14.o $(OBJ)/ec_vulkan_rt_ext.o $(OBJ)/ec_vulkan_debug.o $(OBJ)/ec_vulkan_wsi_win32.o $(OBJ)/ec_vulkan_procaddr.o
WINE_I386_VK_OBJS := $(OBJ)/pe32_bs_bellows_mem_host.o $(OBJ)/pe32_os_win32.o $(OBJ)/pe32_transport_win32.o $(OBJ)/pe32_wsi_win32.o $(OBJ)/pe32_ingress_client.o $(OBJ)/pe32_vulkan_pnext.o $(OBJ)/pe32_vulkan_fe.o $(OBJ)/pe32_vulkan_resources.o $(OBJ)/pe32_vulkan_desc.o $(OBJ)/pe32_vulkan_pipeline.o $(OBJ)/pe32_vulkan_cmdbuf.o $(OBJ)/pe32_vulkan_sync.o $(OBJ)/pe32_vulkan_v14.o $(OBJ)/pe32_vulkan_rt_ext.o $(OBJ)/pe32_vulkan_debug.o $(OBJ)/pe32_vulkan_wsi_win32.o $(OBJ)/pe32_vulkan_procaddr.o
VK_FE_DARWIN_OBJS := $(OBJ)/icd_os_darwin.o $(OBJ)/icd_wsi_darwin.o $(OBJ)/icd_ingress_client.o $(OBJ)/icd_vulkan_pnext.o $(OBJ)/icd_vulkan_fe.o $(OBJ)/icd_vulkan_resources.o $(OBJ)/icd_vulkan_desc.o $(OBJ)/icd_vulkan_pipeline.o $(OBJ)/icd_vulkan_cmdbuf.o $(OBJ)/icd_vulkan_sync.o $(OBJ)/icd_vulkan_v14.o $(OBJ)/icd_vulkan_rt_ext.o $(OBJ)/icd_vulkan_debug.o $(OBJ)/icd_vulkan_procaddr.o
VK_ICD_OBJS      := $(VK_FE_DARWIN_OBJS) $(OBJ)/icd_transport_darwin.o $(OBJ)/icd_entry_darwin.o
VK_KHRONOS_OBJS  := $(VK_FE_DARWIN_OBJS) $(OBJ)/icd_khronos_darwin.o
CFLAGS_VK_ICD    := $(CFLAGS_OBJ) -fPIC -fvisibility=hidden

STEAM_TOOL_ID   ?= notproton-blacksmith-c4
STEAM_TOOL_NAME ?= Blacksmith C4
STEAM_RUNNER_ID ?= 11.23-blacksmith-fex
STEAM_TOOL_DIR  ?= $(HOME)/Library/Application Support/Steam/compatibilitytools.d/$(STEAM_TOOL_ID)
WINE_APP_BUNDLE ?= ../BlacksmithWINE.app

.PHONY: all bellows nibbler smelter tongs anvil casts core window forge sdk-payload runtime install-runtime release wine vk-icd fetch-vkd3d build-lsteamclient test-icd test-icd-run test-with-patrons test-dxvk-wine test-vkd3d-wine test-wine-32 test-lsteamclient-32 test-cts test-cts-run test-smelter test-smelter-run test-tongs test-tongs-run test-anvil test-anvil-run test-casts test-casts-run test-mem-exclusivity audit smoke-regress install-wine install-steam test test-wine clean

all: bellows nibbler smelter tongs anvil casts core window forge $(CAST_DYLIBS) $(LIB_HOST) $(LIB_HOST_DYLIB) $(LIB_INGRESS) $(LIB_SHOPKEEP_RUNNER) $(RUNNER_CLI) wine vk-icd

bellows: $(LIB_BELLOWS)
nibbler: $(LIB_NIBBLER)
smelter: $(LIB_SMELTER)
tongs: $(LIB_TONGS)
anvil: $(LIB_ANVIL)
casts: $(LIB_CASTS)
core: $(LIB_CORE) $(LIB_MEM_HOST)
window: $(LIB_WIN)
forge: $(LIB_FORGE)
wine: $(WINE_SO) $(WINE_DRV_SO) $(LIB_MSYNC) $(DISP_SEED) $(if $(MINGW64),$(LIB_MEM_HOST_PE) $(WINE_DLL) $(WINE_VK_DLL),) $(if $(MINGW_ARM64EC),$(WINE_EC_DLL) $(WINE_EC_VK_DLL),) $(if $(MINGW32),$(LIB_MEM_HOST_PE32) $(WINE_I386_DLL) $(WINE_I386_VK_DLL),)
vk-icd: $(VK_ICD_DYLIB) $(VK_ICD_JSON) $(VK_KHRONOS_DYLIB)

$(OBJ) $(GEN) $(TBIN) $(WINE_EC_DIR) $(WINE_I386_DIR) $(CAST_DYLIB_DIR):
	@mkdir -p $@

$(OBJ)/bellows_bs_bellows_lock.o: bellows/src/bs_bellows_lock.c bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_BELLOWS) -c $< -o $@

$(OBJ)/bellows_bs_bellows_futex.o: bellows/src/bs_bellows_futex.c bellows/contract/bs_bellows_futex.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_BELLOWS) -c $< -o $@

$(OBJ)/bellows_bs_bellows_hash.o: bellows/src/bs_bellows_hash.c bellows/contract/bs_bellows_hash.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_BELLOWS) -c $< -o $@

$(OBJ)/bellows_bs_bellows_mem_host.o: bellows/src/bs_bellows_mem_host.c bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_BELLOWS) -c $< -o $@

$(OBJ)/bellows_bs_bellows_iosurface.o: bellows/src/bs_bellows_iosurface.c bellows/contract/bs_bellows_iosurface.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_BELLOWS) -c $< -o $@

$(OBJ)/bellows_bs_bellows_mem_scratch.o: bellows/src/bs_bellows_mem_scratch.c bellows/contract/bs_bellows_mem_scratch.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_BELLOWS) -c $< -o $@

$(OBJ)/bellows_bs_bellows_os_sys.o: bellows/src/bs_bellows_os_sys.c bellows/contract/bs_bellows_os.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_BELLOWS) -c $< -o $@

$(OBJ)/bellows_bs_bellows_os_fs.o: bellows/src/bs_bellows_os_fs.c bellows/contract/bs_bellows_os.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_BELLOWS) -c $< -o $@

$(OBJ)/bellows_bs_bellows_ipc.o: bellows/src/bs_bellows_ipc.c bellows/contract/bs_bellows_ipc.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_BELLOWS) -c $< -o $@

$(OBJ)/bellows_bs_bellows_audio.o: bellows/src/bs_bellows_audio.c bellows/contract/bs_bellows_audio.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_BELLOWS) -c $< -o $@

$(OBJ)/bellows_bs_bellows_compress.o: bellows/src/bs_bellows_compress.c bellows/contract/bs_bellows_os.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_BELLOWS) -c $< -o $@

$(LIB_BELLOWS): $(BELLOWS_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(OBJ)/nib_%.o: nibbler/src/%.c nibbler/contract/bs_nibbler.h nibbler/contract/bs_nibbler_contract.h nibbler/src/bs_nibbler_internal.h abi/bs_abi_hud_snapshot.h abi/bs_abi_version.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_futex.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_hash.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_NIBBLER) -c $< -o $@

$(LIB_NIBBLER): $(NIBBLER_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(OBJ)/core_bs_core_sync_pool.o: core/src/bs_core_sync_pool.c core/src/bs_core_sync_pool.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_CORE) -c $< -o $@

$(OBJ)/core_bs_core_command_diag.o: core/src/bs_core_command_diag.c core/src/bs_core_command_lane.h core/contract/bs_core_command_contract.h core/contract/bs_core_memory_contract.h core/contract/bs_core_shader_contract.h core/src/bs_core_shader_lane.h core/include/bs_core_abi.h nibbler/contract/bs_nibbler.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_CORE) -c $< -o $@

$(OBJ)/core_bs_core_polish_math.o: core/src/bs_core_polish_math.c core/src/bs_core_polish_lane.h core/contract/bs_core_polish_contract.h core/include/bs_core_abi.h abi/bs_abi_handles.h abi/bs_abi_polish_types.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_CORE) -c $< -o $@

$(OBJ)/core_bs_core_polish_pfx.o: core/polish/bs_core_polish_pfx.c core/polish/bs_core_polish_pfx_internal.h core/contract/bs_core_sync_contract.h core/contract/bs_core_memory_contract.h core/contract/bs_core_resource_contract.h core/contract/bs_core_shader_contract.h core/contract/bs_core_command_contract.h core/contract/bs_core_polish_contract.h abi/bs_abi_polish_types.h abi/bs_abi_handles.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_mem_ops.h nibbler/contract/bs_nibbler.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC -Icore/polish $(INC_CORE) -c $< -o $@

$(OBJ)/core_bs_core_polish_pfx_%.o: core/polish/bs_core_polish_pfx_%.c core/polish/bs_core_polish_pfx_internal.h core/contract/bs_core_sync_contract.h core/contract/bs_core_memory_contract.h core/contract/bs_core_resource_contract.h core/contract/bs_core_shader_contract.h core/contract/bs_core_command_contract.h core/contract/bs_core_polish_contract.h abi/bs_abi_polish_types.h abi/bs_abi_handles.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_mem_ops.h nibbler/contract/bs_nibbler.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC -Icore/polish $(INC_CORE) -c $< -o $@

$(OBJ)/core_bs_core_polish.o: core/src/bs_core_polish.m core/polish/bs_core_polish_pfx_internal.h core/src/bs_core_polish_lane.h core/src/bs_core_command_lane.h core/src/bs_core_shader_lane.h core/src/bs_core_resource_lane.h core/src/bs_core_sync_lane.h core/src/bs_core_sync_pool.h core/src/bs_core_sync_profiler.h core/contract/bs_core_polish_contract.h core/contract/bs_core_command_contract.h core/contract/bs_core_shader_contract.h core/contract/bs_core_resource_contract.h core/contract/bs_core_memory_contract.h core/contract/bs_core_sync_contract.h core/include/bs_core_abi.h abi/bs_abi_polish_types.h abi/bs_abi_handles.h nibbler/contract/bs_nibbler.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_lock.h | $(OBJ)
	$(CC) $(OBJCFLAGS_CORE) -Icore/polish $(INC_CORE) -c $< -o $@

$(OBJ)/core_bs_core_display_decode.o: core/src/bs_core_display_decode.c core/src/bs_core_display_internal.h core/src/bs_core_display_lane.h core/contract/bs_core_display_contract.h core/contract/bs_core_command_contract.h core/contract/bs_core_memory_contract.h core/contract/bs_core_sync_contract.h core/include/bs_core_abi.h nibbler/contract/bs_nibbler.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h bellows/contract/bs_bellows_hash.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_CORE) -c $< -o $@

$(OBJ)/core_%.o: core/src/%.m core/include/bs_core.h core/contract/bs_core_sync_contract.h core/contract/bs_core_memory_contract.h core/contract/bs_core_resource_contract.h core/contract/bs_core_shader_contract.h core/contract/bs_core_command_contract.h core/contract/bs_core_polish_contract.h core/contract/bs_core_display_contract.h core/src/bs_core_sync_lane.h core/src/bs_core_sync_pool.h core/src/bs_core_resource_lane.h core/src/bs_core_resource_internal.h core/src/bs_core_shader_lane.h core/src/bs_core_shader_internal.h core/src/bs_core_command_lane.h core/src/bs_core_command_internal.h core/src/bs_core_polish_lane.h core/src/bs_core_display_lane.h core/src/bs_core_display_internal.h core/src/bs_core_sync_profiler.h core/include/bs_core_abi.h abi/bs_abi_polish_types.h nibbler/contract/bs_nibbler.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_iosurface.h bellows/contract/bs_bellows_os.h bellows/contract/bs_bellows_futex.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_hash.h | $(OBJ)
	$(CC) $(OBJCFLAGS_CORE) $(INC_CORE) -c $< -o $@

$(GEN)/%_air.c: core/shaders/%.metal scripts/bs_metal_to_c.py | $(GEN)
	$(METAL) $(METALFLAGS) -c $< -o $(GEN)/$*.air
	$(METALLIB) $(GEN)/$*.air -o $(GEN)/$*.metallib
	python3 scripts/bs_metal_to_c.py $(GEN)/$*.metallib $@ $(patsubst bs_%,%,$*)_air

$(OBJ)/core_%_air.o: $(GEN)/%_air.c | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC -c $< -o $@

$(LIB_CORE): $(CORE_M_OBJS) $(CORE_C_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(LIB_MEM_HOST): $(OBJ)/bellows_bs_bellows_mem_host.o $(OBJ)/bellows_bs_bellows_os_fs.o
	rm -f $@ && $(AR) rcs $@ $^

$(OBJ)/bs_window_common.o: window/src/bs_window_common.swift window/src/module.modulemap window/src/bs_window_common.h window/include/bs_window.h abi/bs_abi_display_state_wire.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_futex.h bellows/contract/bs_bellows_os.h bellows/contract/bs_bellows_iosurface.h abi/bs_abi_display_metrics.h | $(OBJ)
	$(SWIFTC) $(SWIFTFLAGS_WIN) -module-name BsWindowCommon -c $< -o $@ && touch $@

$(OBJ)/bs_window_raw_mouse.o: window/src/bs_window_raw_mouse.swift window/src/module.modulemap window/src/bs_window_raw_mouse.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(SWIFTC) $(SWIFTFLAGS_WIN) -module-name BsRawMouse -c $< -o $@ && touch $@

$(OBJ)/bs_window_gamepad.o: window/src/bs_window_gamepad.swift window/src/module.modulemap window/src/bs_window_gamepad.h window/include/bs_window.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_lock.h | $(OBJ)
	$(SWIFTC) $(SWIFTFLAGS_WIN) -module-name BsGamepad -c $< -o $@ && touch $@

$(OBJ)/bs_window_hud.o: window/src/bs_window_hud.swift window/src/module.modulemap window/src/bs_window_hud.h window/include/bs_window_overlay.h abi/bs_abi_hud_snapshot.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_iosurface.h | $(OBJ)
	$(SWIFTC) $(SWIFTFLAGS_WIN) -module-name BsWindowHud -c $< -o $@ && touch $@

$(OBJ)/bs_window_overlay.o: window/src/bs_window_overlay.swift window/src/module.modulemap window/src/bs_window_overlay_internal.h window/src/bs_window_hud.h window/src/bs_window_common.h window/include/bs_window_overlay.h abi/bs_abi_hud_snapshot.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_lock.h | $(OBJ)
	$(SWIFTC) $(SWIFTFLAGS_WIN) -module-name BsWindowOverlay -c $< -o $@ && touch $@

$(OBJ)/bs_window.o: window/src/bs_window.swift window/src/module.modulemap window/src/bs_window_common.h window/src/bs_window_overlay_internal.h window/src/bs_window_raw_mouse.h window/src/bs_window_gamepad.h window/include/bs_window.h window/include/bs_window_overlay.h abi/bs_abi_hud_snapshot.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_os.h abi/bs_abi_display_metrics.h | $(OBJ)
	$(SWIFTC) $(SWIFTFLAGS_WIN) -module-name BsWindow -c $< -o $@ && touch $@

$(OBJ)/bs_window_surface.o: window/src/bs_window_surface.swift window/src/module.modulemap window/src/bs_window_common.h window/include/bs_window_surface.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_lock.h | $(OBJ)
	$(SWIFTC) $(SWIFTFLAGS_WIN) -module-name BsSurfaceWindow -c $< -o $@ && touch $@

$(LIB_WIN): $(WIN_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(OBJ)/forge_bs_forge_core_contracts.o: forge/src/bs_forge_core_contracts.c forge/src/bs_forge_internal.h forge/contract/bs_forge_sync_contract.h forge/contract/bs_forge_display_contract.h forge/contract/bs_forge_polish_contract.h forge/contract/bs_forge_pso_contract.h forge/contract/bs_forge_shader_contract.h forge/contract/bs_forge_resource_contract.h forge/contract/bs_forge_frame_contract.h anvil/contract/bs_anvil.h core/contract/bs_core_sync_contract.h core/contract/bs_core_display_contract.h core/contract/bs_core_polish_contract.h core/contract/bs_core_shader_contract.h core/contract/bs_core_memory_contract.h core/contract/bs_core_resource_contract.h core/contract/bs_core_command_contract.h abi/bs_abi_polish_types.h forge/include/bs_forge.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_FORGE) -Ismelter/contract -Ianvil/contract -c $< -o $@

$(OBJ)/forge_bs_forge_contracts.o: forge/src/bs_forge_contracts.c forge/src/bs_forge_internal.h forge/contract/bs_forge_shader_contract.h forge/contract/bs_forge_binding_contract.h forge/contract/bs_forge_frame_contract.h forge/contract/bs_forge_polish_contract.h forge/contract/bs_forge_resource_contract.h smelter/contract/bs_smelter.h tongs/contract/bs_tongs.h anvil/contract/bs_anvil.h anvil/contract/bs_anvil_cast_contract.h core/contract/bs_core_command_contract.h core/contract/bs_core_memory_contract.h core/contract/bs_core_polish_contract.h core/contract/bs_core_shader_contract.h abi/bs_abi_polish_types.h forge/include/bs_forge.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_FORGE) -Ismelter/contract -Itongs/contract -Ianvil/contract -c $< -o $@

$(OBJ)/forge_bs_forge_cast_contracts.o: forge/src/bs_forge_cast_contracts.c forge/include/bs_forge.h anvil/contract/bs_anvil_cast_contract.h casts/contract/bs_cast_vol.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_FORGE) -Ianvil/contract -Icasts/contract -c $< -o $@

$(OBJ)/forge_bs_forge_audio_contracts.o: forge/src/bs_forge_audio_contracts.c forge/contract/bs_forge_audio_contract.h forge/contract/bs_forge_services_contract.h bellows/contract/bs_bellows_audio.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_FORGE) -c $< -o $@

$(OBJ)/forge_bs_forge_host.o: forge/src/bs_forge_host.c forge/src/bs_forge_internal.h forge/src/bs_forge_caps.h forge/include/bs_forge.h forge/contract/bs_forge_services_contract.h forge/contract/bs_forge_runtime_contract.h forge/contract/bs_forge_sync_contract.h forge/contract/bs_forge_display_contract.h forge/contract/bs_forge_polish_contract.h forge/contract/bs_forge_pso_contract.h forge/contract/bs_forge_shader_contract.h forge/contract/bs_forge_resource_contract.h forge/contract/bs_forge_frame_contract.h forge/contract/bs_forge_window_contract.h forge/contract/bs_forge_audio_contract.h forge/contract/bs_forge_config_contract.h abi/bs_abi_config.h bellows/contract/bs_bellows_audio.h abi/bs_abi_window_types.h anvil/contract/bs_anvil.h abi/bs_abi_polish_types.h core/include/bs_core.h core/include/bs_core_abi.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_FORGE) -Ismelter/contract -Ianvil/contract -c $< -o $@

$(OBJ)/forge_%.o: forge/src/%.c forge/src/bs_forge_internal.h forge/src/bs_forge_caps.h forge/include/bs_forge.h forge/contract/bs_forge_services_contract.h forge/contract/bs_forge_sync_contract.h forge/contract/bs_forge_display_contract.h forge/contract/bs_forge_polish_contract.h forge/contract/bs_forge_pso_contract.h forge/contract/bs_forge_shader_contract.h forge/contract/bs_forge_resource_contract.h forge/contract/bs_forge_frame_contract.h anvil/contract/bs_anvil.h abi/bs_abi_polish_types.h core/include/bs_core.h core/include/bs_core_abi.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_FORGE) -Ismelter/contract -Ianvil/contract -c $< -o $@

$(LIB_FORGE): $(FORGE_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(SMELTER_OBJS): bellows/contract/bs_bellows_mem_cpp.hpp bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_os.h abi/bs_abi_binding.h smelter/contract/bs_smelter.h smelter/contract/bs_smelter_ops_cpp.hpp smelter/src/bs_smelter_compiler_internal.hpp smelter/src/bs_smelter_bitstream.hpp smelter/src/bs_smelter_utils_internal.hpp
$(OBJ)/smelter_bs_smelter_backend.o: smelter/src/bs_smelter_backend.cpp nibbler/contract/bs_nibbler.h | $(OBJ)
	$(CXX) $(CXXFLAGS_OBJ) $(INC_SMELTER) -c $< -o $@
$(OBJ)/smelter_%.o: smelter/src/%.cpp | $(OBJ)
	$(CXX) $(CXXFLAGS_OBJ) $(INC_SMELTER) -c $< -o $@

$(LIB_SMELTER): $(SMELTER_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(OBJ)/tongs_bs_tongs.o: tongs/src/bs_tongs.c tongs/contract/bs_tongs.h core/contract/bs_core_memory_contract.h core/contract/bs_core_command_contract.h abi/bs_abi_handles.h bellows/contract/bs_bellows_hash.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_mem_ops.h nibbler/contract/bs_nibbler.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_TONGS) -c $< -o $@

$(LIB_TONGS): $(TONGS_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(OBJ)/anvil_%.o: anvil/src/%.c anvil/src/bs_anvil_internal.h anvil/contract/bs_anvil.h anvil/contract/bs_anvil_cast_contract.h core/contract/bs_core_memory_contract.h core/contract/bs_core_command_contract.h core/contract/bs_core_polish_contract.h core/include/bs_core_abi.h abi/bs_abi_handles.h abi/bs_abi_pass_sig.h abi/bs_abi_polish_types.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_mem_ops.h nibbler/contract/bs_nibbler.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_ANVIL) -c $< -o $@

$(LIB_ANVIL): $(ANVIL_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(OBJ)/casts_bs_cast_vol_plugin.o: casts/src/bs_cast_vol_plugin.c casts/contract/bs_cast_vol.h anvil/contract/bs_anvil_cast_contract.h forge/contract/bs_forge_services_contract.h abi/bs_abi_handles.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_CASTS) -Iforge/contract -c $< -o $@

$(OBJ)/c_entry_vol.o: casts/src/bs_cast_entry.c forge/contract/bs_forge_services_contract.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC -Iforge/contract -DBS_CAST_ENTRY_FN=bs_cast_vol_get_contract_v1 -c $< -o $@

$(CAST_DYLIB_DIR)/vol.bsmith: $(OBJ)/casts_bs_cast_vol.o $(CAST_PLUGIN_OBJ) $(OBJ)/c_entry_vol.o $(LIB_HOST_DYLIB) casts/src/bs_cast_entry.exp abi/bs_abi_version.h | $(CAST_DYLIB_DIR)
	@rm -f $(CAST_DYLIB_DIR)/c_vol.dylib
	$(CC) -arch arm64 -dynamiclib -Wl,-install_name,@rpath/vol.bsmith $(BS_DYLIB_VER_LD) \
		-Wl,-rpath,@loader_path/.. -Wl,-rpath,@loader_path/../bin -Wl,-rpath,@loader_path/../Runtime/bin -Wl,-rpath,@loader_path/../runtime/bin \
		-Wl,-exported_symbols_list,casts/src/bs_cast_entry.exp -o $@ $(OBJ)/casts_bs_cast_vol.o $(CAST_PLUGIN_OBJ) $(OBJ)/c_entry_vol.o $(LIB_HOST_DYLIB)
	@codesign --force --sign - $@ >/dev/null 2>&1

$(OBJ)/casts_%.o: casts/src/%.c casts/contract/bs_cast_vol.h anvil/contract/bs_anvil_cast_contract.h abi/bs_abi_handles.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_mem_ops.h nibbler/contract/bs_nibbler.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fPIC $(INC_CASTS) -c $< -o $@

$(LIB_CASTS): $(CASTS_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(CORE_C_OBJS) $(CORE_M_OBJS) $(FORGE_OBJS) $(HOST_OBJS) $(INGRESS_OBJS): abi/bs_abi_gpu_wire.h abi/bs_abi_binding.h
$(FORGE_OBJS) $(HOST_OBJS) $(INGRESS_OBJS): forge/contract/bs_forge_services_contract.h core/include/bs_core.h core/include/bs_core_abi.h
$(WINE_VK_OBJS) $(WINE_EC_VK_OBJS) $(VK_ICD_OBJS): abi/bs_abi_vk_wire.h abi/bs_abi_gpu_wire.h abi/bs_abi_binding.h

$(OBJ)/bs_shopkeep_host_hud.o: shopkeep/host/src/bs_shopkeep_host_hud.c shopkeep/host/src/bs_shopkeep_host_hud.h abi/bs_abi_version.h forge/contract/bs_forge_display_contract.h window/include/bs_window_overlay.h bellows/contract/bs_bellows_futex.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_os.h core/include/bs_core.h nibbler/contract/bs_nibbler.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_FORGE_HOST) -c $< -o $@

$(OBJ)/bs_shopkeep_config.o: shopkeep/runner/src/bs_shopkeep_config.c shopkeep/runner/include/bs_shopkeep_config.h abi/bs_abi_config.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_policy.o: shopkeep/runner/src/bs_shopkeep_policy.c shopkeep/runner/include/bs_shopkeep_policy.h shopkeep/runner/include/bs_shopkeep_config.h abi/bs_abi_config.h bellows/contract/bs_bellows_lock.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_hotkeys.o: shopkeep/runner/src/bs_shopkeep_hotkeys.c shopkeep/runner/include/bs_shopkeep_hotkeys.h shopkeep/runner/include/bs_shopkeep_config.h abi/bs_abi_config.h abi/bs_abi_window_types.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_version.o: shopkeep/runner/src/bs_shopkeep_version.c shopkeep/runner/include/bs_shopkeep_version.h abi/bs_abi_version.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_patron_manifest.o: shopkeep/runner/src/bs_shopkeep_patron_manifest.c shopkeep/runner/include/bs_shopkeep_patron_manifest.h shopkeep/runner/include/bs_shopkeep_hotkeys.h shopkeep/runner/include/bs_shopkeep_policy.h abi/bs_abi_window_types.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_pe_probe.o: shopkeep/runner/src/bs_shopkeep_pe_probe.c shopkeep/runner/include/bs_shopkeep_pe_probe.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_cap_check.o: shopkeep/runner/src/bs_shopkeep_cap_check.c shopkeep/runner/include/bs_shopkeep_cap_check.h shopkeep/runner/include/bs_shopkeep_patron_manifest.h shopkeep/runner/include/bs_shopkeep_pe_probe.h shopkeep/runner/include/bs_shopkeep_policy.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_shelf_parse.o: shopkeep/runner/src/bs_shopkeep_shelf_parse.c shopkeep/runner/src/bs_shopkeep_shelf_internal.h shopkeep/runner/include/bs_shopkeep_shelf.h shopkeep/runner/include/bs_shopkeep_policy.h shopkeep/runner/include/bs_shopkeep_pe_probe.h bellows/contract/bs_bellows_hash.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_shelf_ops.o: shopkeep/runner/src/bs_shopkeep_shelf_ops.c shopkeep/runner/src/bs_shopkeep_shelf_internal.h shopkeep/runner/include/bs_shopkeep_shelf.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_shelf_patrons.o: shopkeep/runner/src/bs_shopkeep_shelf_patrons.c shopkeep/runner/src/bs_shopkeep_shelf_internal.h shopkeep/runner/include/bs_shopkeep_shelf.h shopkeep/runner/include/bs_shopkeep_patron_manifest.h shopkeep/runner/include/bs_shopkeep_policy.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_shelf.o: shopkeep/runner/src/bs_shopkeep_shelf.c shopkeep/runner/src/bs_shopkeep_shelf_internal.h shopkeep/runner/include/bs_shopkeep_shelf.h shopkeep/runner/include/bs_shopkeep_policy.h shopkeep/runner/include/bs_shopkeep_pe_probe.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_reg.o: shopkeep/runner/src/bs_shopkeep_reg.c shopkeep/runner/include/bs_shopkeep_reg.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_runner_env.o: shopkeep/runner/src/bs_shopkeep_runner_env.c shopkeep/runner/src/bs_shopkeep_runner_internal.h shopkeep/runner/include/bs_shopkeep_config.h abi/bs_abi_config.h shopkeep/runner/include/bs_shopkeep_runner.h shopkeep/runner/include/bs_shopkeep_hotkeys.h shopkeep/runner/include/bs_shopkeep_shelf.h shopkeep/runner/include/bs_shopkeep_pe_probe.h shopkeep/runner/include/bs_shopkeep_policy.h shopkeep/runner/include/bs_shopkeep_reg.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_runner_profile.o: shopkeep/runner/src/bs_shopkeep_runner_profile.c shopkeep/runner/src/bs_shopkeep_runner_internal.h shopkeep/runner/include/bs_shopkeep_config.h abi/bs_abi_config.h shopkeep/runner/include/bs_shopkeep_runner.h shopkeep/runner/include/bs_shopkeep_shelf.h shopkeep/runner/include/bs_shopkeep_pe_probe.h shopkeep/runner/include/bs_shopkeep_policy.h shopkeep/runner/include/bs_shopkeep_reg.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_runner_stage.o: shopkeep/runner/src/bs_shopkeep_runner_stage.c shopkeep/runner/src/bs_shopkeep_runner_internal.h shopkeep/runner/include/bs_shopkeep_config.h abi/bs_abi_config.h shopkeep/runner/include/bs_shopkeep_runner.h shopkeep/runner/include/bs_shopkeep_shelf.h shopkeep/runner/include/bs_shopkeep_pe_probe.h shopkeep/runner/include/bs_shopkeep_policy.h shopkeep/runner/include/bs_shopkeep_reg.h bellows/contract/bs_bellows_hash.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(OBJ)/bs_shopkeep_runner.o: shopkeep/runner/src/bs_shopkeep_runner.c shopkeep/runner/src/bs_shopkeep_runner_internal.h shopkeep/runner/include/bs_shopkeep_config.h abi/bs_abi_config.h shopkeep/runner/include/bs_shopkeep_runner.h shopkeep/runner/include/bs_shopkeep_cap_check.h shopkeep/runner/include/bs_shopkeep_shelf.h shopkeep/runner/include/bs_shopkeep_pe_probe.h shopkeep/runner/include/bs_shopkeep_policy.h shopkeep/runner/include/bs_shopkeep_reg.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(LIB_SHOPKEEP_RUNNER): $(RUNNER_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(OBJ)/tool_bs_tool_shopkeep_runner.o: tools/bs_tool_shopkeep_runner.c shopkeep/runner/include/bs_shopkeep_runner.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_SHOPKEEP_RUNNER) -c $< -o $@

$(RUNNER_CLI): $(OBJ)/tool_bs_tool_shopkeep_runner.o $(LIB_SHOPKEEP_RUNNER) $(LIB_BELLOWS) | $(BUILD)
	$(CC) $(CFLAGS_STRICT) $< $(LIB_SHOPKEEP_RUNNER) $(LIB_BELLOWS) -o $@

$(OBJ)/bs_shopkeep_host_policy.o: shopkeep/host/src/bs_shopkeep_host_policy.c shopkeep/host/src/bs_shopkeep_host_policy.h shopkeep/runner/include/bs_shopkeep_policy.h forge/include/bs_forge.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_FORGE_HOST) -c $< -o $@

$(OBJ)/bs_shopkeep_host_plugin.o: shopkeep/host/src/bs_shopkeep_host_plugin.c shopkeep/host/src/bs_shopkeep_host_plugin.h shopkeep/host/src/bs_shopkeep_host_policy.h shopkeep/host/include/bs_shopkeep_host.h shopkeep/runner/include/bs_shopkeep_patron_manifest.h shopkeep/runner/include/bs_shopkeep_version.h abi/bs_abi_version.h forge/include/bs_forge.h bellows/contract/bs_bellows_os.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_FORGE_HOST) -c $< -o $@

$(OBJ)/bs_shopkeep_host_postfx.o: shopkeep/host/src/bs_shopkeep_host_postfx.c shopkeep/host/src/bs_shopkeep_host_postfx.h forge/contract/bs_forge_polish_contract.h abi/bs_abi_polish_types.h forge/include/bs_forge.h window/include/bs_window.h bellows/contract/bs_bellows_mem_ops.h bellows/contract/bs_bellows_os.h nibbler/contract/bs_nibbler.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_FORGE_HOST) -c $< -o $@

$(OBJ)/bs_shopkeep_host_selftest_ui.o: shopkeep/host/src/bs_shopkeep_host_selftest_ui.c shopkeep/host/src/bs_shopkeep_host_selftest_ui.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_FORGE_HOST) -c $< -o $@

$(OBJ)/bs_shopkeep_host_selftest_hud.o: shopkeep/host/src/bs_shopkeep_host_selftest_hud.c shopkeep/host/src/bs_shopkeep_host_selftest_hud.h shopkeep/host/src/bs_shopkeep_host_selftest_ui.h abi/bs_abi_selftest.h abi/bs_abi_patron_services.h shopkeep/host/include/bs_shopkeep_host.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_FORGE_HOST) -c $< -o $@

$(OBJ)/bs_shopkeep_host_selftest.o: shopkeep/host/src/bs_shopkeep_host_selftest.c shopkeep/host/src/bs_shopkeep_host_selftest_hud.h abi/bs_abi_selftest.h shopkeep/host/include/bs_shopkeep_host.h forge/contract/bs_forge_display_contract.h forge/contract/bs_forge_frame_contract.h forge/contract/bs_forge_sync_contract.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_FORGE_HOST) -c $< -o $@

$(OBJ)/bs_shopkeep_host.o: shopkeep/host/src/bs_shopkeep_host.c shopkeep/host/include/bs_shopkeep_host.h shopkeep/host/src/bs_shopkeep_host_hud.h shopkeep/host/src/bs_shopkeep_host_policy.h shopkeep/host/src/bs_shopkeep_host_plugin.h shopkeep/host/src/bs_shopkeep_host_postfx.h shopkeep/runner/include/bs_shopkeep_config.h shopkeep/runner/include/bs_shopkeep_hotkeys.h shopkeep/runner/include/bs_shopkeep_version.h abi/bs_abi_config.h abi/bs_abi_version.h forge/include/bs_forge.h forge/contract/bs_forge_audio_contract.h forge/contract/bs_forge_config_contract.h forge/contract/bs_forge_frame_contract.h forge/contract/bs_forge_polish_contract.h forge/contract/bs_forge_shader_contract.h forge/contract/bs_forge_window_contract.h bellows/contract/bs_bellows_audio.h anvil/contract/bs_anvil.h smelter/contract/bs_smelter.h core/contract/bs_core_command_contract.h core/contract/bs_core_memory_contract.h core/contract/bs_core_polish_contract.h core/contract/bs_core_resource_contract.h core/contract/bs_core_sync_contract.h abi/bs_abi_polish_types.h window/include/bs_window.h window/include/bs_window_overlay.h bellows/contract/bs_bellows_os.h nibbler/contract/bs_nibbler.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_FORGE_HOST) -c $< -o $@

$(LIB_HOST): $(HOST_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(LIB_HOST_DYLIB): $(LIB_HOST) $(LIB_FORGE) $(LIB_SMELTER) $(LIB_TONGS) $(LIB_ANVIL) $(LIB_CASTS) $(LIB_WIN) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) shopkeep/host/bs_shopkeep_host.exp abi/bs_abi_version.h
	@rm -f $(BUILD)/libblacksmith_host.dylib
	$(CXX) -arch arm64 -dynamiclib -Wl,-install_name,@rpath/blacksmith.bsmith $(BS_DYLIB_VER_LD) \
		-Wl,-exported_symbols_list,shopkeep/host/bs_shopkeep_host.exp \
		-o $@ $(LIB_HOST) $(LIB_FORGE) $(LIB_SMELTER) $(LIB_TONGS) $(LIB_ANVIL) $(LIB_CASTS) $(LIB_WIN) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_ALL)
	@codesign --force --sign - $@ >/dev/null 2>&1

sdk-payload: $(LIB_HOST_DYLIB) $(LIB_BELLOWS) $(VK_KHRONOS_DYLIB) $(SDK_PUB_HDRS) $(SDK_CPP_HDRS) \
             shopkeep/runner/patrons.conf scripts/audit_masterlist.py abi/bs_abi_version.h LICENSE NOTICE | $(BUILD)
	@rm -rf "$(SDK_PAYLOAD_DIR)"
	@mkdir -p "$(SDK_PAYLOAD_DIR)/include" "$(SDK_PAYLOAD_DIR)/lib" "$(SDK_PAYLOAD_DIR)/share" "$(SDK_PAYLOAD_DIR)/bin"
	@cp $(SDK_PUB_HDRS) $(SDK_CPP_HDRS) "$(SDK_PAYLOAD_DIR)/include/"
	@cp "$(LIB_HOST_DYLIB)" "$(LIB_BELLOWS)" "$(VK_KHRONOS_DYLIB)" "$(SDK_PAYLOAD_DIR)/lib/"
	@codesign --force --sign - "$(SDK_PAYLOAD_DIR)/lib/blacksmith.bsmith" "$(SDK_PAYLOAD_DIR)/lib/blacksmith_vk_khronos.bsmith" >/dev/null 2>&1
	@cp shopkeep/runner/patrons.conf "$(SDK_PAYLOAD_DIR)/share/patrons.conf"
	@cp scripts/audit_masterlist.py "$(SDK_PAYLOAD_DIR)/bin/bs-source-audit"
	@chmod +x "$(SDK_PAYLOAD_DIR)/bin/bs-source-audit"
	@cp LICENSE "$(SDK_PAYLOAD_DIR)/LICENSE"
	@cp NOTICE "$(SDK_PAYLOAD_DIR)/NOTICE"
	@printf '%s\n' "$(BS_VER_STRING)" > "$(SDK_PAYLOAD_DIR)/VERSION"
	@echo "[OK] Packaged Forge SDK payload -> $(SDK_PAYLOAD_DIR)/"

runtime: $(CAST_DYLIBS) $(RUNNER_CLI) $(LIB_HOST_DYLIB) \
         $(WINE_SO) $(WINE_DRV_SO) $(DISP_SEED) $(VK_ICD_DYLIB) $(VK_ICD_JSON) $(VK_KHRONOS_DYLIB) \
         $(WINE_EC_DLL) $(WINE_EC_VK_DLL) \
         $(WINE_I386_DLL) $(WINE_I386_VK_DLL) \
         shopkeep/runner/patrons.conf steam-tool/run steam-tool/toolmanifest.vdf shopkeep/runner/shelves/shelf_wine1123/shelf.conf LICENSE NOTICE | $(BUILD)
	@rm -rf "$(RUNTIME_DIR)"
	@mkdir -p "$(RUNTIME_DIR)/Casts" \
	          "$(RUNTIME_DIR)/bin/arm64ec" \
	          "$(RUNTIME_DIR)/bin/i386" \
	          "$(RUNTIME_DIR)/bin/drv" \
	          "$(RUNTIME_DIR)/Shelves" \
	          "$(RUNTIME_DIR)/steam-tool"
	@cp shopkeep/runner/patrons.conf "$(RUNTIME_DIR)/patrons.conf"
	@cp $(CAST_DYLIBS) "$(RUNTIME_DIR)/Casts/"
	@cp $(RUNNER_CLI) "$(RUNTIME_DIR)/bin/bs_shopkeep_runner"
	@chmod +x "$(RUNTIME_DIR)/bin/bs_shopkeep_runner"
	@cp $(WINE_SO) "$(RUNTIME_DIR)/bin/bs_forge_ingress.so"
	@cp $(LIB_HOST_DYLIB) "$(RUNTIME_DIR)/bin/blacksmith.bsmith"
	@cp $(DISP_SEED) "$(RUNTIME_DIR)/bin/bs_display_seed"
	@chmod +x "$(RUNTIME_DIR)/bin/bs_display_seed"
	@cp $(VK_ICD_DYLIB) "$(RUNTIME_DIR)/bin/blacksmith_vk_icd.bsmith"
	@cp $(VK_ICD_JSON) "$(RUNTIME_DIR)/bin/blacksmith_icd.json"
	@cp $(VK_KHRONOS_DYLIB) "$(RUNTIME_DIR)/bin/blacksmith_vk_khronos.bsmith"
	@cp $(WINE_EC_DLL) "$(RUNTIME_DIR)/bin/arm64ec/bs_forge_ingress.dll"
	@cp $(WINE_EC_VK_DLL) "$(RUNTIME_DIR)/bin/arm64ec/vulkan-1.dll"
	@cp $(WINE_I386_DLL) "$(RUNTIME_DIR)/bin/i386/bs_forge_ingress.dll"
	@cp $(WINE_I386_VK_DLL) "$(RUNTIME_DIR)/bin/i386/vulkan-1.dll"
	@if [ -d "$(BUILD)/vkd3d/x64" ]; then \
		mkdir -p "$(RUNTIME_DIR)/bin/vkd3d"; \
		cp -R "$(BUILD)/vkd3d/." "$(RUNTIME_DIR)/bin/vkd3d/"; \
	fi
	@cp -R wine/drv/. "$(RUNTIME_DIR)/bin/drv/"
	@cp -R shopkeep/runner/shelves/. "$(RUNTIME_DIR)/Shelves/"
	@find "$(RUNTIME_DIR)" -name '.DS_Store' -delete
	@cp LICENSE "$(RUNTIME_DIR)/LICENSE"
	@cp NOTICE "$(RUNTIME_DIR)/NOTICE"
	@printf '%s\n' "$(BS_VER_STRING)" > "$(RUNTIME_DIR)/VERSION"
	@cp steam-tool/run "$(RUNTIME_DIR)/steam-tool/run"
	@cp steam-tool/toolmanifest.vdf "$(RUNTIME_DIR)/steam-tool/toolmanifest.vdf"
	@chmod +x "$(RUNTIME_DIR)/steam-tool/run"
	@codesign --force --sign - \
		"$(RUNTIME_DIR)/Casts/vol.bsmith" \
		"$(RUNTIME_DIR)/bin/bs_shopkeep_runner" \
		"$(RUNTIME_DIR)/bin/blacksmith.bsmith" \
		"$(RUNTIME_DIR)/bin/bs_forge_ingress.so" \
		"$(RUNTIME_DIR)/bin/bs_display_seed" \
		"$(RUNTIME_DIR)/bin/blacksmith_vk_icd.bsmith" \
		"$(RUNTIME_DIR)/bin/blacksmith_vk_khronos.bsmith" \
		"$(RUNTIME_DIR)/bin/drv/aarch64-unix/wineblacksmith.so" >/dev/null 2>&1
	@echo "[OK] Packaged pre-compiled Blacksmith runtime -> $(RUNTIME_DIR)/"

install-runtime: runtime
	@mkdir -p "$(DESTDIR)$(RUNTIME_PREFIX)"
	@rm -rf "$(DESTDIR)$(RUNTIME_PREFIX)/Casts" "$(DESTDIR)$(RUNTIME_PREFIX)/bin" "$(DESTDIR)$(RUNTIME_PREFIX)/Shelves" "$(DESTDIR)$(RUNTIME_PREFIX)/steam-tool" "$(DESTDIR)$(RUNTIME_PREFIX)/patrons.conf" "$(DESTDIR)$(RUNTIME_PREFIX)/LICENSE" "$(DESTDIR)$(RUNTIME_PREFIX)/NOTICE" "$(DESTDIR)$(RUNTIME_PREFIX)/VERSION"
	@cp -R "$(RUNTIME_DIR)/." "$(DESTDIR)$(RUNTIME_PREFIX)/"
	@chmod +x "$(DESTDIR)$(RUNTIME_PREFIX)/bin/bs_shopkeep_runner" "$(DESTDIR)$(RUNTIME_PREFIX)/bin/bs_display_seed" "$(DESTDIR)$(RUNTIME_PREFIX)/steam-tool/run"
	@echo "[OK] Installed pre-compiled Blacksmith runtime -> $(DESTDIR)$(RUNTIME_PREFIX)/"

release: audit
	@mkdir -p "$(RELEASE_DIR)/Runtime" "$(RELEASE_DIR)/Forge" "$(BUILD)/release"
	@rm -rf "$(RELEASE_DIR)/Runtime/Casts" "$(RELEASE_DIR)/Runtime/bin" "$(RELEASE_DIR)/Runtime/Shelves" "$(RELEASE_DIR)/Runtime/steam-tool" "$(RELEASE_DIR)/Runtime/patrons.conf" "$(RELEASE_DIR)/Runtime/LICENSE" "$(RELEASE_DIR)/Runtime/NOTICE" "$(RELEASE_DIR)/Runtime/VERSION"
	@cp -R "$(RUNTIME_DIR)/." "$(RELEASE_DIR)/Runtime/"
	@chmod +x "$(RELEASE_DIR)/Runtime/bin/bs_shopkeep_runner" "$(RELEASE_DIR)/Runtime/bin/bs_display_seed" "$(RELEASE_DIR)/Runtime/steam-tool/run"
	@rm -f "$(BUILD)/release/Blacksmith-Runtime-$(BS_VER_STRING).zip" "$(BUILD)/release/Blacksmith-Forge-SDK-Payload-$(BS_VER_STRING).tar.gz" "$(BUILD)/release/vol.bsmith" "$(BUILD)/release/blacksmith-source.json"
	@rm -f "$(RELEASE_DIR)/Forge/Blacksmith-Runtime-$(BS_VER_STRING).zip" "$(RELEASE_DIR)/Forge/Blacksmith-Forge-SDK-Payload-$(BS_VER_STRING).tar.gz" "$(RELEASE_DIR)/Forge/vol.bsmith" "$(RELEASE_DIR)/Forge/blacksmith-source.json"
	@(cd "$(RUNTIME_DIR)" && /usr/bin/zip -q -r -y "$(CURDIR)/$(BUILD)/release/Blacksmith-Runtime-$(BS_VER_STRING).zip" Casts bin Shelves steam-tool patrons.conf LICENSE NOTICE VERSION -x '*.DS_Store')
	@COPYFILE_DISABLE=1 tar -czf "$(BUILD)/release/Blacksmith-Forge-SDK-Payload-$(BS_VER_STRING).tar.gz" -C "$(SDK_PAYLOAD_DIR)" include lib share bin LICENSE NOTICE VERSION
	@cp -f "$(RUNTIME_DIR)/Casts/vol.bsmith" "$(BUILD)/release/vol.bsmith"
	@python3 scripts/audit_masterlist.py --stamp-release \
		--source blacksmith-source.json \
		--out "$(BUILD)/release/blacksmith-source.json" \
		--tag "v$(BS_VER_STRING)" \
		--version "$(BS_VER_STRING)" \
		--asset "runtime=$(BUILD)/release/Blacksmith-Runtime-$(BS_VER_STRING).zip" \
		--asset "sdk_payload=$(BUILD)/release/Blacksmith-Forge-SDK-Payload-$(BS_VER_STRING).tar.gz" \
		--asset "vol=$(BUILD)/release/vol.bsmith"
	@cp -f "$(BUILD)/release/Blacksmith-Runtime-$(BS_VER_STRING).zip" "$(BUILD)/release/Blacksmith-Forge-SDK-Payload-$(BS_VER_STRING).tar.gz" "$(BUILD)/release/vol.bsmith" "$(BUILD)/release/blacksmith-source.json" "$(RELEASE_DIR)/Forge/"
	@codesign --verify --strict \
		"$(RELEASE_DIR)/Runtime/Casts/vol.bsmith" \
		"$(RELEASE_DIR)/Runtime/bin/blacksmith.bsmith" \
		"$(RELEASE_DIR)/Runtime/bin/blacksmith_vk_icd.bsmith" \
		"$(RELEASE_DIR)/Runtime/bin/blacksmith_vk_khronos.bsmith" \
		"$(SDK_PAYLOAD_DIR)/lib/blacksmith.bsmith" \
		"$(SDK_PAYLOAD_DIR)/lib/blacksmith_vk_khronos.bsmith" || { echo "[FAIL] codesign verify failed on released .bsmith libraries"; exit 1; }
	@echo "[OK] Staged Blacksmith Forge Runtime & SDK-Payload release -> $(BUILD)/release/ & $(RELEASE_DIR)/{Runtime,Forge}/"

$(OBJ)/bs_shopkeep_gdi_window.o: shopkeep/ingress/src/bs_shopkeep_gdi_window.c shopkeep/ingress/src/bs_shopkeep_gdi_window.h shopkeep/ingress/include/bs_shopkeep_ingress.h abi/bs_abi_patron_services.h window/include/bs_window_surface.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fvisibility=hidden $(INC_FORGE_GDI_HOST) -c $< -o $@

$(OBJ)/bs_shopkeep_ingress.o: shopkeep/ingress/src/bs_shopkeep_ingress.c shopkeep/ingress/src/bs_shopkeep_gdi_window.h shopkeep/host/include/bs_shopkeep_host.h shopkeep/ingress/include/bs_shopkeep_ingress.h forge/contract/bs_forge_sync_contract.h forge/contract/bs_forge_polish_contract.h forge/contract/bs_forge_frame_contract.h anvil/contract/bs_anvil.h abi/bs_abi_polish_types.h abi/bs_abi_patron_services.h abi/bs_abi_guest_rpc.h smelter/contract/bs_smelter.h nibbler/contract/bs_nibbler.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_FORGE_INGRESS) -c $< -o $@

$(LIB_INGRESS): $(INGRESS_OBJS)
	rm -f $@ && $(AR) rcs $@ $^

$(OBJ)/bs_wine_unixlib.o: wine/src/bs_wine_unixlib.c wine/include/bs_wine_abi.h shopkeep/ingress/include/bs_shopkeep_ingress.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -fblocks -fPIC $(INC_WINE_UNIXLIB) -c $< -o $@

$(WINE_SO): $(OBJ)/bs_wine_unixlib.o $(LIB_INGRESS) $(LIB_HOST_DYLIB) abi/bs_abi_version.h
	rm -f $@
	$(CC) -arch arm64 -dynamiclib -Wl,-install_name,@rpath/bs_forge_ingress.so $(BS_DYLIB_VER_LD) \
		-Wl,-rpath,@loader_path -Wl,-rpath,@loader_path/.. \
		-o $@ $(OBJ)/bs_wine_unixlib.o $(LIB_INGRESS) $(LIB_HOST_DYLIB) -framework CoreFoundation
	@mkdir -p $(BUILD)/aarch64-unix
	@rm -f $(BUILD)/aarch64-unix/libblacksmith_host.dylib
	@ln -sfn ../bs_forge_ingress.so $(BUILD)/aarch64-unix/bs_forge_ingress.so
	@ln -sfn ../blacksmith.bsmith $(BUILD)/aarch64-unix/blacksmith.bsmith

$(OBJ)/bs_drv_display.o: wine/drv/src/bs_drv_display.c wine/drv/src/bs_drv_display.h abi/bs_abi_display_state_wire.h | $(OBJ)
	$(CC) $(CFLAGS_WINEDRV) -c $< -o $@

$(OBJ)/bs_drv_gdi_bridge.o: wine/drv/src/bs_drv_gdi_bridge.c wine/drv/src/bs_drv_gdi_bridge.h abi/bs_abi_ingress_wire.h shopkeep/ingress/include/bs_shopkeep_ingress.h wine/include/bs_wine_abi.h | $(OBJ)
	$(CC) $(CFLAGS_WINEDRV) -c $< -o $@

$(OBJ)/bs_drv_input.o: wine/drv/src/bs_drv_input.c wine/drv/src/bs_drv_input.h wine/drv/src/bs_drv_gdi_bridge.h abi/bs_abi_display_cmd_wire.h shopkeep/ingress/include/bs_shopkeep_ingress.h | $(OBJ)
	$(CC) $(CFLAGS_WINEDRV) -c $< -o $@

$(OBJ)/wineblacksmith_unix.o: wine/drv/src/wineblacksmith_unix.c wine/drv/src/bs_drv_display.h wine/drv/src/bs_drv_gdi_bridge.h wine/drv/src/bs_drv_input.h | $(OBJ)
	$(CC) $(CFLAGS_WINEDRV) -c $< -o $@

$(WINE_DRV_SO): $(WINE_DRV_OBJS) $(OBJ)/bellows_bs_bellows_mem_host.o abi/bs_abi_version.h
	@mkdir -p $(dir $@)
	rm -f $@
	$(CC) -arch arm64 -dynamiclib -Wl,-install_name,@rpath/wineblacksmith.so $(BS_DYLIB_VER_LD) -Wl,-undefined,dynamic_lookup -o $@ $(WINE_DRV_OBJS) $(OBJ)/bellows_bs_bellows_mem_host.o

$(OBJ)/darwin_msync.o: wine/msync/darwin_msync.c wine/msync/darwin_msync.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) -Iwine/msync $(INC_BELLOWS) -c $< -o $@

$(LIB_MSYNC): $(OBJ)/darwin_msync.o | $(BUILD)
	rm -f $@ && $(AR) rcs $@ $^

$(OBJ)/bs_shopkeep_display_seed.o: shopkeep/ingress/src/bs_shopkeep_display_seed.c window/include/bs_window.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(CC) $(CFLAGS_OBJ) $(INC_WINDOW) -c $< -o $@

$(DISP_SEED): $(OBJ)/bs_shopkeep_display_seed.o $(LIB_WIN) $(LIB_BELLOWS) | $(BUILD)
	$(CC) $(CFLAGS_STRICT) $^ $(FW_WINDOW) -lc++ -o $@

$(OBJ)/pe_bs_bellows_mem_host.o: bellows/src/bs_bellows_mem_host.c bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_BELLOWS) -c $< -o $@

$(LIB_MEM_HOST_PE): $(OBJ)/pe_bs_bellows_mem_host.o | $(BUILD)
	rm -f $@ && $(patsubst %-gcc,%-ar,$(MINGW64)) rcs $@ $^

$(OBJ)/pe_bs_wine_bridge_pe.o: wine/src/bs_wine_bridge_pe.c wine/include/bs_wine_abi.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) -Iwine/include $(INC_BELLOWS) -c $< -o $@

$(WINE_DLL): $(OBJ)/pe_bs_wine_bridge_pe.o $(OBJ)/pe_bs_bellows_mem_host.o | $(BUILD)
	$(MINGW64) $(CFLAGS_PE) -shared $^ -o $@

$(OBJ)/pe_os_win32.o: wine/vk_pe/bs_vk_os_win32.c wine/vk_pe/bs_vk_os.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_transport_win32.o: wine/vk_pe/bs_vk_transport_win32.c wine/vk_pe/bs_vk_ingress_client.h shopkeep/ingress/include/bs_shopkeep_ingress.h wine/include/bs_wine_abi.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_wsi_win32.o: wine/vk_pe/bs_vk_wsi_win32.c wine/vk_pe/bs_vk_wsi.h wine/vk_pe/bs_vk_os.h abi/bs_abi_display_cmd_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_ingress_client.o: wine/vk_pe/bs_vk_ingress_client.c wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_pnext.o: wine/vk_pe/bs_vk_fe_pnext.c wine/vk_pe/bs_vk_fe_pnext.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_fe.o: wine/vk_pe/bs_vulkan_pe.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_pnext.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_resources.o: wine/vk_pe/bs_vk_fe_resources.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_desc.o: wine/vk_pe/bs_vk_fe_desc.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_pipeline.o: wine/vk_pe/bs_vk_fe_pipeline.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_cmdbuf.o: wine/vk_pe/bs_vk_fe_cmdbuf.c wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_sync.o: wine/vk_pe/bs_vk_fe_sync.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_v14.o: wine/vk_pe/bs_vk_fe_v14.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_rt_ext.o: wine/vk_pe/bs_vk_fe_rt_ext.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_fe_pipeline.h wine/vk_pe/bs_vk_pe_interop.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_debug.o: wine/vk_pe/bs_vk_fe_debug.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_wsi_win32.o: wine/vk_pe/bs_vk_fe_wsi_win32.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_resources.h wine/vk_pe/bs_vk_fe_procaddr.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe_vulkan_procaddr.o: wine/vk_pe/bs_vk_fe_procaddr.c wine/vk_pe/bs_vk_wsi.h wine/vk_pe/bs_vk_fe_procaddr.h | $(OBJ)
	$(MINGW64) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(WINE_VK_DLL): $(WINE_VK_OBJS) wine/vk_pe/bs_vulkan_pe.def | $(BUILD)
	$(MINGW64) $(CFLAGS_PE) -shared $^ -o $@

$(OBJ)/ec_bs_bellows_mem_host.o: bellows/src/bs_bellows_mem_host.c bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_BELLOWS) -c $< -o $@
$(OBJ)/ec_bs_wine_bridge_pe.o: wine/src/bs_wine_bridge_pe.c wine/include/bs_wine_abi.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) -Iwine/include $(INC_BELLOWS) -c $< -o $@
$(WINE_EC_DLL): $(OBJ)/ec_bs_wine_bridge_pe.o $(OBJ)/ec_bs_bellows_mem_host.o | $(WINE_EC_DIR)
	$(MINGW_ARM64EC) $(CFLAGS_PE) -shared -Wl,-e,DllMain $^ -o $@

$(OBJ)/ec_os_win32.o: wine/vk_pe/bs_vk_os_win32.c wine/vk_pe/bs_vk_os.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_transport_win32.o: wine/vk_pe/bs_vk_transport_win32.c wine/vk_pe/bs_vk_ingress_client.h shopkeep/ingress/include/bs_shopkeep_ingress.h wine/include/bs_wine_abi.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_wsi_win32.o: wine/vk_pe/bs_vk_wsi_win32.c wine/vk_pe/bs_vk_wsi.h wine/vk_pe/bs_vk_os.h abi/bs_abi_display_cmd_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_ingress_client.o: wine/vk_pe/bs_vk_ingress_client.c wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_pnext.o: wine/vk_pe/bs_vk_fe_pnext.c wine/vk_pe/bs_vk_fe_pnext.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_fe.o: wine/vk_pe/bs_vulkan_pe.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_pnext.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_resources.o: wine/vk_pe/bs_vk_fe_resources.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_desc.o: wine/vk_pe/bs_vk_fe_desc.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_pipeline.o: wine/vk_pe/bs_vk_fe_pipeline.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_cmdbuf.o: wine/vk_pe/bs_vk_fe_cmdbuf.c wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_sync.o: wine/vk_pe/bs_vk_fe_sync.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_v14.o: wine/vk_pe/bs_vk_fe_v14.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_rt_ext.o: wine/vk_pe/bs_vk_fe_rt_ext.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_fe_pipeline.h wine/vk_pe/bs_vk_pe_interop.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_debug.o: wine/vk_pe/bs_vk_fe_debug.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_wsi_win32.o: wine/vk_pe/bs_vk_fe_wsi_win32.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_resources.h wine/vk_pe/bs_vk_fe_procaddr.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/ec_vulkan_procaddr.o: wine/vk_pe/bs_vk_fe_procaddr.c wine/vk_pe/bs_vk_wsi.h wine/vk_pe/bs_vk_fe_procaddr.h | $(OBJ)
	$(MINGW_ARM64EC) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(WINE_EC_VK_DLL): $(WINE_EC_VK_OBJS) wine/vk_pe/bs_vulkan_pe.def | $(WINE_EC_DIR)
	$(MINGW_ARM64EC) $(CFLAGS_PE) -shared -Wl,-e,DllMain $^ -o $@

$(OBJ)/pe32_bs_bellows_mem_host.o: bellows/src/bs_bellows_mem_host.c bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_BELLOWS) -c $< -o $@

$(LIB_MEM_HOST_PE32): $(OBJ)/pe32_bs_bellows_mem_host.o | $(BUILD)
	rm -f $@ && $(patsubst %-gcc,%-ar,$(MINGW32)) rcs $@ $^
$(OBJ)/pe32_bs_wine_bridge_pe.o: wine/src/bs_wine_bridge_pe.c wine/include/bs_wine_abi.h bellows/contract/bs_bellows_mem_ops.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) -Iwine/include $(INC_BELLOWS) -c $< -o $@
$(WINE_I386_DLL): $(OBJ)/pe32_bs_wine_bridge_pe.o $(OBJ)/pe32_bs_bellows_mem_host.o | $(WINE_I386_DIR)
	$(MINGW32) $(CFLAGS_PE) -shared $^ -o $@

$(OBJ)/pe32_os_win32.o: wine/vk_pe/bs_vk_os_win32.c wine/vk_pe/bs_vk_os.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_transport_win32.o: wine/vk_pe/bs_vk_transport_win32.c wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h shopkeep/ingress/include/bs_shopkeep_ingress.h wine/include/bs_wine_abi.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_wsi_win32.o: wine/vk_pe/bs_vk_wsi_win32.c wine/vk_pe/bs_vk_wsi.h wine/vk_pe/bs_vk_os.h abi/bs_abi_display_cmd_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_ingress_client.o: wine/vk_pe/bs_vk_ingress_client.c wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_pnext.o: wine/vk_pe/bs_vk_fe_pnext.c wine/vk_pe/bs_vk_fe_pnext.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_fe.o: wine/vk_pe/bs_vulkan_pe.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_pnext.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_resources.o: wine/vk_pe/bs_vk_fe_resources.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_desc.o: wine/vk_pe/bs_vk_fe_desc.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_pipeline.o: wine/vk_pe/bs_vk_fe_pipeline.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_cmdbuf.o: wine/vk_pe/bs_vk_fe_cmdbuf.c wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_sync.o: wine/vk_pe/bs_vk_fe_sync.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_v14.o: wine/vk_pe/bs_vk_fe_v14.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_rt_ext.o: wine/vk_pe/bs_vk_fe_rt_ext.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_fe_pipeline.h wine/vk_pe/bs_vk_pe_interop.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_debug.o: wine/vk_pe/bs_vk_fe_debug.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_wsi_win32.o: wine/vk_pe/bs_vk_fe_wsi_win32.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_resources.h wine/vk_pe/bs_vk_fe_procaddr.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(OBJ)/pe32_vulkan_procaddr.o: wine/vk_pe/bs_vk_fe_procaddr.c wine/vk_pe/bs_vk_wsi.h wine/vk_pe/bs_vk_fe_procaddr.h | $(OBJ)
	$(MINGW32) $(CFLAGS_PE_OBJ) $(INC_PE_VK) -c $< -o $@
$(WINE_I386_VK_DLL): $(WINE_I386_VK_OBJS) wine/vk_pe/bs_vulkan_pe.def | $(WINE_I386_DIR)
	$(MINGW32) $(CFLAGS_PE) -shared -Wl,--enable-stdcall-fixup -Wl,--kill-at $^ -o $@

$(OBJ)/icd_os_darwin.o: wine/vk_icd/bs_vk_os_darwin.c wine/vk_pe/bs_vk_os.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_transport_darwin.o: wine/vk_icd/bs_vk_transport_darwin.c wine/vk_pe/bs_vk_ingress_client.h shopkeep/ingress/include/bs_shopkeep_ingress.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_wsi_darwin.o: wine/vk_icd/bs_vk_wsi_darwin.c wine/vk_pe/bs_vk_wsi.h wine/vk_pe/bs_vk_fe_procaddr.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_ingress_client.o: wine/vk_pe/bs_vk_ingress_client.c wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_vulkan_pnext.o: wine/vk_pe/bs_vk_fe_pnext.c wine/vk_pe/bs_vk_fe_pnext.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_vulkan_fe.o: wine/vk_pe/bs_vulkan_pe.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_pnext.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_vulkan_resources.o: wine/vk_pe/bs_vk_fe_resources.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_vulkan_desc.o: wine/vk_pe/bs_vk_fe_desc.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_vulkan_pipeline.o: wine/vk_pe/bs_vk_fe_pipeline.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_vulkan_cmdbuf.o: wine/vk_pe/bs_vk_fe_cmdbuf.c wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_vulkan_sync.o: wine/vk_pe/bs_vk_fe_sync.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_vulkan_v14.o: wine/vk_pe/bs_vk_fe_v14.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_ingress_client.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_vulkan_rt_ext.o: wine/vk_pe/bs_vk_fe_rt_ext.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_fe_desc.h wine/vk_pe/bs_vk_fe_pipeline.h wine/vk_pe/bs_vk_pe_interop.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_vulkan_debug.o: wine/vk_pe/bs_vk_fe_debug.c wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_fe_cmdbuf.h wine/vk_pe/bs_vk_os.h wine/vk_pe/bs_vk_wsi.h abi/bs_abi_vk_wire.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_vulkan_procaddr.o: wine/vk_pe/bs_vk_fe_procaddr.c wine/vk_pe/bs_vk_wsi.h wine/vk_pe/bs_vk_fe_procaddr.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_entry_darwin.o: wine/vk_icd/bs_vk_icd_darwin.c wine/vk_pe/bs_vk_fe_procaddr.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@
$(OBJ)/icd_khronos_darwin.o: wine/vk_icd/bs_vk_khronos_darwin.c abi/bs_abi_vk_wire.h shopkeep/ingress/include/bs_shopkeep_ingress.h bellows/contract/bs_bellows_mem_ops.h wine/vk_pe/bs_vk_fe_core.h wine/vk_pe/bs_vk_ingress_client.h | $(OBJ)
	$(CC) $(CFLAGS_VK_ICD) $(INC_VK_ICD) -c $< -o $@

$(VK_ICD_DYLIB): $(VK_ICD_OBJS) $(LIB_INGRESS) $(LIB_HOST_DYLIB) wine/vk_icd/bs_vk_icd_darwin.exp abi/bs_abi_version.h | $(BUILD)
	@rm -f $(BUILD)/libbs_vulkan_icd.dylib
	$(CC) -arch arm64 -dynamiclib -Wl,-install_name,@rpath/blacksmith_vk_icd.bsmith $(BS_DYLIB_VER_LD) \
		-Wl,-rpath,@loader_path -Wl,-rpath,@loader_path/.. \
		-Wl,-exported_symbols_list,wine/vk_icd/bs_vk_icd_darwin.exp \
		-o $@ $(VK_ICD_OBJS) $(LIB_INGRESS) $(LIB_HOST_DYLIB)
	@codesign --force --sign - $@ >/dev/null 2>&1

$(VK_KHRONOS_DYLIB): $(VK_KHRONOS_OBJS) $(LIB_MEM_HOST) wine/vk_icd/bs_vk_khronos_darwin.exp abi/bs_abi_version.h | $(BUILD)
	@rm -f $(BUILD)/libbs_vk_khronos.dylib
	$(CC) -arch arm64 -dynamiclib -Wl,-install_name,@rpath/blacksmith_vk_khronos.bsmith $(BS_DYLIB_VER_LD) \
		-Wl,-exported_symbols_list,wine/vk_icd/bs_vk_khronos_darwin.exp \
		-o $@ $(VK_KHRONOS_OBJS) $(LIB_MEM_HOST)
	@codesign --force --sign - $@ >/dev/null 2>&1

$(VK_ICD_JSON): $(VK_ICD_DYLIB) | $(BUILD)
	@printf '{\n    "file_format_version": "1.0.0",\n    "ICD": {\n        "library_path": "./blacksmith_vk_icd.bsmith",\n        "api_version": "1.4.0",\n        "is_portability_driver": false\n    }\n}\n' > $@

test-icd: audit test-icd-run

test-icd-run: vk-icd $(LIB_NIBBLER) $(LIB_BELLOWS) | $(TBIN)
	@if [ -z "$(BLACKSMITH_PATRONS_DIR)" ] || [ ! -d "$(BLACKSMITH_PATRONS_DIR)/vk.patron" ]; then \
		echo "[FAIL] test-icd-run requires external Patrons: set BLACKSMITH_PATRONS_DIR=/path/to/patrons (containing vk.patron)"; exit 1; \
	fi
	$(CC) $(CFLAGS_STRICT) $(INC_NIBBLER) $(VK_ICD_INC) wine/vk_icd/tests/test_bs_vk_icd_unit.c wine/vk_icd/tests/vk_icd_nibbler_gate.c $(LIB_NIBBLER) $(LIB_BELLOWS) -lz -o $(TBIN)/test_bs_vk_icd_unit
	BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" BS_CORE_STRICT=1 BLACKSMITH_VK_STRICT=1 MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_vk_icd_unit $(CURDIR)/$(VK_ICD_DYLIB)
	$(CC) $(CFLAGS_STRICT) $(INC_NIBBLER) $(VK_ICD_INC) wine/vk_icd/tests/test_bs_vk_timeline_poll_gpu.c wine/vk_icd/tests/vk_icd_nibbler_gate.c $(LIB_NIBBLER) $(LIB_BELLOWS) -lz -lpthread -o $(TBIN)/test_bs_vk_timeline_poll_gpu
	BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" BS_CORE_STRICT=1 BLACKSMITH_VK_STRICT=1 MTL_DEBUG_LAYER=1 MTLF_VK_HEADLESS=1 $(TBIN)/test_bs_vk_timeline_poll_gpu $(CURDIR)/$(VK_ICD_DYLIB)
	$(CC) $(CFLAGS_STRICT) $(INC_BELLOWS) $(VK_ICD_INC) wine/vk_icd/tests/test_bs_vk_spec_contracts.c $(LIB_MEM_HOST) -o $(TBIN)/test_bs_vk_spec_contracts
	BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" BS_CORE_STRICT=1 BLACKSMITH_VK_STRICT=1 MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_vk_spec_contracts $(CURDIR)/$(VK_ICD_DYLIB)
	$(CC) $(CFLAGS_STRICT) $(INC_BELLOWS) $(VK_ICD_INC) wine/vk_icd/tests/test_bs_vk_fe_hardening.c $(LIB_MEM_HOST) -o $(TBIN)/test_bs_vk_fe_hardening
	BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" BS_CORE_STRICT=1 BLACKSMITH_VK_STRICT=1 MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_vk_fe_hardening $(CURDIR)/$(VK_ICD_DYLIB)
	$(CC) $(CFLAGS_STRICT) $(INC_NIBBLER) $(VK_ICD_INC) wine/vk_icd/tests/test_bs_vk_driver_audit_gpu.c wine/vk_icd/tests/vk_icd_nibbler_gate.c $(LIB_NIBBLER) $(LIB_BELLOWS) -lz -o $(TBIN)/test_bs_vk_driver_audit_gpu
	BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" BS_CORE_STRICT=1 BLACKSMITH_VK_STRICT=1 MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_vk_driver_audit_gpu $(CURDIR)/$(VK_ICD_DYLIB)
	@if [ -f "$(VULKAN_SDK_ROOT)/lib/libvulkan.1.dylib" ]; then \
		$(CC) $(CFLAGS_STRICT) $(INC_NIBBLER) $(VK_ICD_INC) -L$(VULKAN_SDK_ROOT)/lib -Wl,-rpath,$(VULKAN_SDK_ROOT)/lib \
			wine/vk_icd/tests/test_bs_vk_icd_validation_gpu.c wine/vk_icd/tests/vk_icd_nibbler_gate.c $(LIB_NIBBLER) $(LIB_BELLOWS) -lz -lvulkan -o $(TBIN)/test_bs_vk_icd_validation_gpu && \
		BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" \
		VK_LAYER_PATH="$(VULKAN_SDK_ROOT)/share/vulkan/explicit_layer.d" \
		VK_DRIVER_FILES="$(CURDIR)/$(VK_ICD_JSON)" \
		BS_CORE_STRICT=1 BLACKSMITH_VK_STRICT=1 MTL_DEBUG_LAYER=1 MTLF_VK_AIR_STATS=1 \
			$(TBIN)/test_bs_vk_icd_validation_gpu 2>&1 | tee $(TBIN)/test_bs_vk_icd_validation_gpu.log && \
		grep -q "BS_VK_ICD_VALIDATION_GPU: fails=0" $(TBIN)/test_bs_vk_icd_validation_gpu.log && \
		grep -qE "\[subsys\.vk\].*shader_libs_summary \(slot=[1-9][0-9]* " $(TBIN)/test_bs_vk_icd_validation_gpu.log && \
		grep -qE "\[engine\.dair\].*reject_summary \(slot=[1-9][0-9]* gen=0 " $(TBIN)/test_bs_vk_icd_validation_gpu.log && \
		echo "[PASS] VERIFIED Smelter AIR telemetry (Nibbler): all user shaders compiled via Apple AIR (rejected=0)" && \
		$(CC) $(CFLAGS_STRICT) $(INC_NIBBLER) $(VK_ICD_INC) wine/vk_icd/tests/test_bs_vk_icd_k4_gpu.c wine/vk_icd/tests/vk_icd_nibbler_gate.c $(LIB_NIBBLER) $(LIB_BELLOWS) -lz -o $(TBIN)/test_bs_vk_icd_k4_gpu && \
		BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" \
		VK_LAYER_PATH="$(VULKAN_SDK_ROOT)/share/vulkan/explicit_layer.d" \
		VK_DRIVER_FILES="$(CURDIR)/$(VK_ICD_JSON)" \
		BS_CORE_STRICT=1 BLACKSMITH_VK_STRICT=1 MTL_DEBUG_LAYER=1 MTLF_VK_HEADLESS=1 $(TBIN)/test_bs_vk_icd_k4_gpu && \
		$(CC) $(CFLAGS_STRICT) $(INC_NIBBLER) $(VK_ICD_INC) -L$(VULKAN_SDK_ROOT)/lib -Wl,-rpath,$(VULKAN_SDK_ROOT)/lib \
			wine/vk_icd/tests/test_bs_vk_dxvk_exts_gpu.c wine/vk_icd/tests/vk_icd_nibbler_gate.c $(LIB_NIBBLER) $(LIB_BELLOWS) -lz -lvulkan -o $(TBIN)/test_bs_vk_dxvk_exts_gpu && \
		BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" \
		VK_LAYER_PATH="$(VULKAN_SDK_ROOT)/share/vulkan/explicit_layer.d" \
		VK_DRIVER_FILES="$(CURDIR)/$(VK_ICD_JSON)" \
		BS_CORE_STRICT=1 BLACKSMITH_VK_STRICT=1 MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_vk_dxvk_exts_gpu && \
		$(CC) $(CFLAGS_STRICT) $(INC_NIBBLER) $(VK_ICD_INC) -L$(VULKAN_SDK_ROOT)/lib -Wl,-rpath,$(VULKAN_SDK_ROOT)/lib \
			wine/vk_icd/tests/test_bs_vk_xfb_gpu.c wine/vk_icd/tests/vk_icd_nibbler_gate.c $(LIB_NIBBLER) $(LIB_BELLOWS) -lz -lvulkan -o $(TBIN)/test_bs_vk_xfb_gpu && \
		BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" \
		VK_LAYER_PATH="$(VULKAN_SDK_ROOT)/share/vulkan/explicit_layer.d" \
		VK_DRIVER_FILES="$(CURDIR)/$(VK_ICD_JSON)" \
		BS_CORE_STRICT=1 BLACKSMITH_VK_STRICT=1 MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_vk_xfb_gpu && \
		$(CC) $(CFLAGS_STRICT) $(INC_NIBBLER) $(VK_ICD_INC) -L$(VULKAN_SDK_ROOT)/lib -Wl,-rpath,$(VULKAN_SDK_ROOT)/lib \
			wine/vk_icd/tests/test_bs_vk_core_features_gpu.c wine/vk_icd/tests/vk_icd_nibbler_gate.c $(LIB_NIBBLER) $(LIB_BELLOWS) -lz -lvulkan -o $(TBIN)/test_bs_vk_core_features_gpu && \
		BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" \
		VK_LAYER_PATH="$(VULKAN_SDK_ROOT)/share/vulkan/explicit_layer.d" \
		VK_DRIVER_FILES="$(CURDIR)/$(VK_ICD_JSON)" \
		BS_CORE_STRICT=1 BLACKSMITH_VK_STRICT=1 MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_vk_core_features_gpu && \
		$(CC) $(CFLAGS_STRICT) $(INC_NIBBLER) $(VK_ICD_INC) -L$(VULKAN_SDK_ROOT)/lib -Wl,-rpath,$(VULKAN_SDK_ROOT)/lib \
			wine/vk_icd/tests/test_bs_vk_mutable_uab_gpu.c wine/vk_icd/tests/vk_icd_nibbler_gate.c $(LIB_NIBBLER) $(LIB_BELLOWS) -lz -lvulkan -o $(TBIN)/test_bs_vk_mutable_uab_gpu && \
		BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" \
		VK_LAYER_PATH="$(VULKAN_SDK_ROOT)/share/vulkan/explicit_layer.d" \
		VK_DRIVER_FILES="$(CURDIR)/$(VK_ICD_JSON)" \
		BS_CORE_STRICT=1 BLACKSMITH_VK_STRICT=1 MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_vk_mutable_uab_gpu; \
	fi

test-cts: audit test-cts-run

test-cts-run: vk-icd
	python3 scripts/run_cts.py --wave1

install-wine: wine $(LIB_HOST_DYLIB)
	@if [ ! -f "$(WINE_APP_ROOT)/aarch64-windows/vulkan-1.dll.stock_bak" ] && [ -f "$(WINE_APP_ROOT)/aarch64-windows/vulkan-1.dll" ]; then \
		cp "$(WINE_APP_ROOT)/aarch64-windows/vulkan-1.dll" "$(WINE_APP_ROOT)/aarch64-windows/vulkan-1.dll.stock_bak"; \
	fi
	@if [ ! -f "$(WINE_APP_ROOT)/i386-windows/vulkan-1.dll.stock_bak" ] && [ -f "$(WINE_APP_ROOT)/i386-windows/vulkan-1.dll" ]; then \
		cp "$(WINE_APP_ROOT)/i386-windows/vulkan-1.dll" "$(WINE_APP_ROOT)/i386-windows/vulkan-1.dll.stock_bak"; \
	fi
	rm -f "$(WINE_APP_ROOT)/aarch64-unix/bs_forge_ingress.so" "$(WINE_APP_ROOT)/aarch64-unix/libblacksmith_host.dylib" "$(WINE_APP_ROOT)/aarch64-unix/blacksmith.bsmith" "$(WINE_APP_ROOT)/aarch64-unix/wineblacksmith.so"
	cp $(WINE_SO) "$(WINE_APP_ROOT)/aarch64-unix/bs_forge_ingress.so"
	cp $(LIB_HOST_DYLIB) "$(WINE_APP_ROOT)/aarch64-unix/blacksmith.bsmith"
	cp $(WINE_DRV_SO) "$(WINE_APP_ROOT)/aarch64-unix/wineblacksmith.so"
	cp $(WINE_EC_DLL) "$(WINE_APP_ROOT)/aarch64-windows/bs_forge_ingress.dll"
	cp $(WINE_EC_VK_DLL) "$(WINE_APP_ROOT)/aarch64-windows/vulkan-1.dll"
	cp wine/drv/aarch64-windows/wineblacksmith.drv "$(WINE_APP_ROOT)/aarch64-windows/wineblacksmith.drv"
	cp $(WINE_I386_DLL) "$(WINE_APP_ROOT)/i386-windows/bs_forge_ingress.dll"
	cp $(WINE_I386_VK_DLL) "$(WINE_APP_ROOT)/i386-windows/vulkan-1.dll"
	cp wine/drv/i386-windows/wineblacksmith.drv "$(WINE_APP_ROOT)/i386-windows/wineblacksmith.drv"
	@if [ -f "$(BUILD)/lsteamclient/aarch64-unix/lsteamclient.so" ]; then \
		rm -f "$(WINE_APP_ROOT)/aarch64-unix/lsteamclient.so"; \
		cp "$(BUILD)/lsteamclient/aarch64-unix/lsteamclient.so" "$(WINE_APP_ROOT)/aarch64-unix/lsteamclient.so"; \
	fi
	@echo "Installed Blacksmith C2 ARM64 UnixLib + wineblacksmith.so + ARM64EC & i386 WoW64 PE DLLs into $(WINE_APP_ROOT)"

install-steam: build-lsteamclient install-wine fetch-vkd3d $(CAST_DYLIBS) $(LIB_HOST_DYLIB) $(RUNNER_CLI)
	@rm -rf "$(STEAM_TOOL_DIR)/Patrons" "$(STEAM_TOOL_DIR)/Casts" "$(STEAM_TOOL_DIR)/bin/drv" "$(STEAM_TOOL_DIR)/bin/dxvk" "$(STEAM_TOOL_DIR)/bin/bs_shopkeep_runner" "$(STEAM_TOOL_DIR)/bin/bs_forge_ingress.so" "$(STEAM_TOOL_DIR)/bin/libblacksmith_host.dylib" "$(STEAM_TOOL_DIR)/bin/blacksmith.bsmith" "$(STEAM_TOOL_DIR)/bin/aarch64-unix/bs_forge_ingress.so" "$(STEAM_TOOL_DIR)/bin/aarch64-unix/libblacksmith_host.dylib" "$(STEAM_TOOL_DIR)/bin/aarch64-unix/blacksmith.bsmith" "$(STEAM_TOOL_DIR)/bin/bs_display_seed"
	@mkdir -p "$(STEAM_TOOL_DIR)/bin/aarch64-unix" "$(STEAM_TOOL_DIR)/bin/arm64ec" "$(STEAM_TOOL_DIR)/bin/i386" "$(STEAM_TOOL_DIR)/bin/drv" "$(STEAM_TOOL_DIR)/bin/vkd3d" "$(STEAM_TOOL_DIR)/Casts" "$(STEAM_TOOL_DIR)/Patrons" "$(STEAM_TOOL_DIR)/Shelves"
	@rm -rf "$(STEAM_TOOL_DIR)/app-root" "$(STEAM_TOOL_DIR)/notproton-runner" "$(STEAM_TOOL_DIR)/bs_pe_probe.py" "$(STEAM_TOOL_DIR)/bin/x86_64-windows" "$(STEAM_TOOL_DIR)/bin/vulkan-1.dll" "$(STEAM_TOOL_DIR)/bin/aarch64-unix/bs_inproc_forge.so"
	cp steam-tool/run "$(STEAM_TOOL_DIR)/run"
	printf '"compatibilitytools"\n{\n  "compat_tools"\n  {\n    "%s"\n    {\n      "install_path" "."\n      "display_name" "%s"\n      "from_oslist" "windows"\n      "to_oslist" "macos"\n    }\n  }\n}\n' "$(STEAM_TOOL_ID)" "$(STEAM_TOOL_NAME)" > "$(STEAM_TOOL_DIR)/compatibilitytool.vdf"
	cp steam-tool/toolmanifest.vdf "$(STEAM_TOOL_DIR)/toolmanifest.vdf"
	chmod +x "$(STEAM_TOOL_DIR)/run"
	@if [ ! -f "$(STEAM_TOOL_DIR)/.keep-blacksmith" ]; then \
		printf 'Custom %s (Shopkeep direct Metal 4 compatibility tool).\n' "$(STEAM_TOOL_NAME)" > "$(STEAM_TOOL_DIR)/.keep-blacksmith"; \
	fi
	@if [ ! -f "$(STEAM_TOOL_DIR)/patrons.conf" ]; then \
		cp shopkeep/runner/patrons.conf "$(STEAM_TOOL_DIR)/patrons.conf"; \
	fi
	@if [ -n "$(PATRONS_STAGE_DIR)" ] && [ -d "$(PATRONS_STAGE_DIR)" ]; then \
		for pb in "$(PATRONS_STAGE_DIR)"/*.patron; do \
			[ -d "$$pb" ] && cp -R "$$pb" "$(STEAM_TOOL_DIR)/Patrons/"; \
		done; \
	fi
	cp $(CAST_DYLIBS) "$(STEAM_TOOL_DIR)/Casts/"
	cp -R shopkeep/runner/shelves/. "$(STEAM_TOOL_DIR)/Shelves/"
	cp -R "$(BUILD)/vkd3d/." "$(STEAM_TOOL_DIR)/bin/vkd3d/"
	cp $(RUNNER_CLI) "$(STEAM_TOOL_DIR)/bin/bs_shopkeep_runner"
	chmod +x "$(STEAM_TOOL_DIR)/bin/bs_shopkeep_runner"
	cp $(WINE_SO) "$(STEAM_TOOL_DIR)/bin/bs_forge_ingress.so"
	cp $(LIB_HOST_DYLIB) "$(STEAM_TOOL_DIR)/bin/blacksmith.bsmith"
	cp $(WINE_SO) "$(STEAM_TOOL_DIR)/bin/aarch64-unix/bs_forge_ingress.so"
	cp $(LIB_HOST_DYLIB) "$(STEAM_TOOL_DIR)/bin/aarch64-unix/blacksmith.bsmith"
	cp $(WINE_EC_DLL) "$(STEAM_TOOL_DIR)/bin/arm64ec/bs_forge_ingress.dll"
	cp $(WINE_EC_VK_DLL) "$(STEAM_TOOL_DIR)/bin/arm64ec/vulkan-1.dll"
	cp $(WINE_I386_DLL) "$(STEAM_TOOL_DIR)/bin/i386/bs_forge_ingress.dll"
	cp $(WINE_I386_VK_DLL) "$(STEAM_TOOL_DIR)/bin/i386/vulkan-1.dll"
	cp $(DISP_SEED) "$(STEAM_TOOL_DIR)/bin/bs_display_seed"
	chmod +x "$(STEAM_TOOL_DIR)/bin/bs_display_seed"
	cp -R wine/drv/. "$(STEAM_TOOL_DIR)/bin/drv/"
	@codesign --force --sign - \
		"$(STEAM_TOOL_DIR)/Casts/vol.bsmith" \
		"$(STEAM_TOOL_DIR)/bin/bs_shopkeep_runner" \
		"$(STEAM_TOOL_DIR)/bin/bs_display_seed" \
		"$(STEAM_TOOL_DIR)/bin/blacksmith.bsmith" \
		"$(STEAM_TOOL_DIR)/bin/bs_forge_ingress.so" \
		"$(STEAM_TOOL_DIR)/bin/aarch64-unix/blacksmith.bsmith" \
		"$(STEAM_TOOL_DIR)/bin/aarch64-unix/bs_forge_ingress.so" \
		"$(STEAM_TOOL_DIR)/bin/drv/aarch64-unix/wineblacksmith.so" >/dev/null 2>&1
	@if [ -d "$(WINE_APP_BUNDLE)/Contents/SharedSupport/CrossOver/lib/wine" ]; then \
		ln -sfn "$$(cd "$(WINE_APP_BUNDLE)" && pwd)" "$(STEAM_TOOL_DIR)/BlacksmithWINE.app"; \
	fi
	@echo "Installed self-contained $(STEAM_TOOL_NAME) Steam tool (Shopkeep direct runner -> BlacksmithWINE.app) into $(STEAM_TOOL_DIR)"

# ---- Fast Regression Smoke Gate (Audit First + Pure-Blacksmith Spine & Casts) ----
smoke-regress: all audit test-smelter-run test-tongs-run test-anvil-run test-casts-run
	@echo "SMOKE_REGRESS: ALL PASSED"

# ---- Full Test Suite (Audit-First Gate -> Unit + AppKit + Real Metal 4 GPU + Wine UnixLib) ----
test-smelter: audit test-smelter-run

test-smelter-run: $(LIB_SMELTER) $(LIB_NIBBLER) $(LIB_BELLOWS) | $(TBIN)
	$(CC) $(CFLAGS_STRICT) $(INC_SMELTER_PURE) smelter/tests/test_smelter_neutral.c $(LIB_SMELTER) $(LIB_NIBBLER) $(LIB_BELLOWS) -lc++ -lz -o $(TBIN)/test_smelter_neutral
	$(TBIN)/test_smelter_neutral
	$(CC) $(CFLAGS_STRICT) $(INC_SMELTER_PURE) smelter/tests/test_smelter_hardening.c $(LIB_SMELTER) $(LIB_NIBBLER) $(LIB_BELLOWS) -lc++ -lz -o $(TBIN)/test_smelter_hardening
	$(TBIN)/test_smelter_hardening

test-tongs: audit test-tongs-run

test-tongs-run: $(LIB_FORGE) $(LIB_TONGS) $(LIB_ANVIL) $(LIB_SMELTER) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(TBIN)/test_bs_tongs_read_tbl_air.o | $(TBIN)
	$(CC) $(CFLAGS_STRICT) $(INC_TONGS_PUB) tongs/tests/test_bs_tongs_gpu.c $(TBIN)/test_bs_tongs_read_tbl_air.o $(LIB_FORGE) $(LIB_TONGS) $(LIB_ANVIL) $(LIB_SMELTER) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -lc++ -o $(TBIN)/test_bs_tongs_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_tongs_gpu

test-anvil: audit test-anvil-run

test-anvil-run: $(LIB_FORGE) $(LIB_ANVIL) $(LIB_TONGS) $(LIB_SMELTER) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(TBIN)/test_bs_anvil_tile_invert_air.o | $(TBIN)
	$(CC) $(CFLAGS_STRICT) $(INC_ANVIL_PUB) -Ismelter/contract anvil/tests/test_bs_anvil_gpu.c anvil/tests/test_bs_anvil_hardening.c $(TBIN)/test_bs_anvil_tile_invert_air.o $(LIB_FORGE) $(LIB_ANVIL) $(LIB_TONGS) $(LIB_SMELTER) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -lc++ -o $(TBIN)/test_bs_anvil_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_anvil_gpu

test-casts: audit test-casts-run

test-casts-run: $(LIB_CASTS) $(LIB_ANVIL) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(TBIN)/test_bs_cast_vol_bc4_air.o | $(TBIN)
	$(CC) $(CFLAGS_STRICT) $(INC_CASTS_PUB) casts/tests/test_bs_cast_vol_gpu.c $(TBIN)/test_bs_cast_vol_bc4_air.o $(LIB_CASTS) $(LIB_ANVIL) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -lc++ -lm -o $(TBIN)/test_bs_cast_vol_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_cast_vol_gpu

$(TBIN)/core_test_harness.o: core/tests/core_test_harness.c core/tests/core_test_harness.h core/include/bs_core.h core/include/bs_core_abi.h $(wildcard core/contract/*.h) $(wildcard abi/*.h) | $(TBIN)
	$(CC) $(CFLAGS_OBJ) $(INC_CORE) -Icore/tests -c core/tests/core_test_harness.c -o $(TBIN)/core_test_harness.o

vpath test_%.metal core/tests/shaders tongs/tests/shaders anvil/tests/shaders casts/tests/shaders

$(GEN)/test_m4_%_air.c: test_m4_%.metal scripts/bs_metal_to_c.py | $(GEN)
	$(METAL) $(METAL4FLAGS) -c $< -o $(GEN)/test_m4_$*.air
	$(METALLIB) $(GEN)/test_m4_$*.air -o $(GEN)/test_m4_$*.metallib
	python3 scripts/bs_metal_to_c.py $(GEN)/test_m4_$*.metallib $@ test_m4_$*_air

$(GEN)/test_%_air.c: test_%.metal scripts/bs_metal_to_c.py | $(GEN)
	$(METAL) $(METALFLAGS) -c $< -o $(GEN)/test_$*.air
	$(METALLIB) $(GEN)/test_$*.air -o $(GEN)/test_$*.metallib
	python3 scripts/bs_metal_to_c.py $(GEN)/test_$*.metallib $@ test_$*_air

$(TBIN)/test_%_air.o: $(GEN)/test_%_air.c | $(TBIN)
	$(CC) $(CFLAGS_OBJ) -c $< -o $@

TEST_AIR_OBJS := \
	$(TBIN)/test_core_polish_custom_air.o \
	$(TBIN)/test_core_gpu_bench_air.o \
	$(TBIN)/test_core_multi_inst_air.o \
	$(TBIN)/test_core_snapshot_air.o \
	$(TBIN)/test_core_event_sync_air.o \
	$(TBIN)/test_core_nibbler_air.o \
	$(TBIN)/test_core_profiler_air.o \
	$(TBIN)/test_core_pso_cache_air.o \
	$(TBIN)/test_core_pso_dedup_a_air.o \
	$(TBIN)/test_core_pso_dedup_b_air.o \
	$(TBIN)/test_core_parallel_air.o \
	$(TBIN)/test_core_parallel_inv_air.o \
	$(TBIN)/test_core_m4ext_air.o \
	$(TBIN)/test_core_m4ext_bin_air.o \
	$(TBIN)/test_core_m4ext_stitch_air.o \
	$(TBIN)/test_m4_core_ext_log_air.o \
	$(TBIN)/test_core_render_air.o \
	$(TBIN)/test_core_render_f6_vs_air.o \
	$(TBIN)/test_core_render_f6_vs2_air.o \
	$(TBIN)/test_core_render_f6_fs_air.o \
	$(TBIN)/test_m4_core_render_tensor_air.o

test: audit $(TBIN)/core_test_harness.o $(TEST_AIR_OBJS) | $(TBIN)
	@echo "=== [1/32] test_bs_mem_api + test_bs_mem_cpp (pure C23 + C++20 unified bs_mem + lane telemetry + lifecycle, MTL_DEBUG_LAYER=1) ==="
	$(CC) $(CFLAGS_STRICT) $(INC_CORE) -Icore/tests core/tests/test_bs_mem_api.c $(TBIN)/core_test_harness.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -lc++ -o $(TBIN)/test_bs_mem_api
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_mem_api
	$(CXX) $(CXXFLAGS_MIR) $(INC_BELLOWS) core/tests/test_bs_mem_cpp.cpp $(LIB_BELLOWS) -o $(TBIN)/test_bs_mem_cpp
	$(TBIN)/test_bs_mem_cpp

	@echo "=== [2/32] test_bs_futex + test_bs_lock + test_bs_hash + test_bs_nibbler + test_bs_nibbler_gpu + test_bs_core_parallel + test_bs_core_event_sync + test_bs_core_profiler_gpu (MTL_DEBUG_LAYER=1) ==="
	$(CC) $(CFLAGS_STRICT) $(INC_BELLOWS) core/tests/test_bs_futex.c $(LIB_BELLOWS) -lpthread -o $(TBIN)/test_bs_futex
	$(TBIN)/test_bs_futex
	$(CC) $(CFLAGS_STRICT) $(INC_BELLOWS) core/tests/test_bs_lock.c $(LIB_BELLOWS) -lpthread -o $(TBIN)/test_bs_lock
	$(TBIN)/test_bs_lock
	$(CC) $(CFLAGS_STRICT) $(INC_BELLOWS) core/tests/test_bs_hash.c $(LIB_BELLOWS) -o $(TBIN)/test_bs_hash
	$(TBIN)/test_bs_hash
	$(CC) $(CFLAGS_STRICT) $(INC_BELLOWS) bellows/tests/test_bs_bellows_audio.c $(LIB_BELLOWS) -framework AudioToolbox -lm -o $(TBIN)/test_bs_bellows_audio
	$(TBIN)/test_bs_bellows_audio
	$(CC) $(CFLAGS_STRICT) $(INC_BELLOWS) bellows/tests/test_bs_bellows_os_capture.c $(LIB_BELLOWS) -o $(TBIN)/test_bs_bellows_os_capture
	$(TBIN)/test_bs_bellows_os_capture
	$(CC) $(CFLAGS_STRICT) $(INC_BELLOWS) bellows/tests/test_bs_bellows_os_proc.c $(LIB_BELLOWS) -lpthread -o $(TBIN)/test_bs_bellows_os_proc
	$(TBIN)/test_bs_bellows_os_proc
	$(CC) $(CFLAGS_STRICT) $(INC_BELLOWS) bellows/tests/test_bs_bellows_ipc.c $(LIB_BELLOWS) -lpthread -o $(TBIN)/test_bs_bellows_ipc
	$(TBIN)/test_bs_bellows_ipc
	$(CC) $(CFLAGS_STRICT) $(INC_BELLOWS) bellows/tests/test_bs_bellows_scratch.c $(LIB_BELLOWS) -lpthread -o $(TBIN)/test_bs_bellows_scratch
	$(TBIN)/test_bs_bellows_scratch
	$(CC) $(CFLAGS_STRICT) $(INC_NIBBLER) nibbler/tests/test_bs_nibbler.c $(LIB_NIBBLER) $(LIB_BELLOWS) -lpthread -lz -o $(TBIN)/test_bs_nibbler
	$(TBIN)/test_bs_nibbler
	$(CXX) $(OBJCXXFLAGS) $(INC_CORE) -Icore/tests core/tests/test_bs_nibbler_gpu.mm $(TBIN)/core_test_harness.o $(TBIN)/test_core_nibbler_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -o $(TBIN)/test_bs_nibbler_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_nibbler_gpu
	$(CXX) $(OBJCXXFLAGS) $(INC_CORE) -Icore/tests core/tests/test_bs_core_parallel.mm $(TBIN)/core_test_harness.o $(TBIN)/test_core_parallel_air.o $(TBIN)/test_core_parallel_inv_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -o $(TBIN)/test_bs_core_parallel
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_parallel
	$(CXX) $(OBJCXXFLAGS) $(INC_CORE) -Icore/tests core/tests/test_bs_core_event_sync.mm $(TBIN)/core_test_harness.o $(TBIN)/test_core_event_sync_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -o $(TBIN)/test_bs_core_event_sync
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_event_sync
	$(CXX) $(OBJCXXFLAGS) $(INC_CORE) -Icore/tests core/tests/test_bs_core_profiler_gpu.mm $(TBIN)/core_test_harness.o $(TBIN)/test_core_profiler_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -o $(TBIN)/test_bs_core_profiler_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_profiler_gpu

	@echo "=== [3/32] test_bs_core_multi_instance + test_bs_core_pso_cache_gpu (pure C23, MTL_DEBUG_LAYER=1) ==="
	$(CXX) $(OBJCXXFLAGS) $(INC_CORE) -Icore/tests core/tests/test_bs_core_multi_instance.mm $(TBIN)/core_test_harness.o $(TBIN)/test_core_multi_inst_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -o $(TBIN)/test_bs_core_multi_instance
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_multi_instance
	$(CC) $(CFLAGS_STRICT) $(INC_CORE) -Icore/tests core/tests/test_bs_core_pso_cache_gpu.c $(TBIN)/core_test_harness.o $(TBIN)/test_core_pso_cache_air.o $(TBIN)/test_core_pso_dedup_a_air.o $(TBIN)/test_core_pso_dedup_b_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -lc++ -o $(TBIN)/test_bs_core_pso_cache_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_pso_cache_gpu
	$(CC) $(CFLAGS_STRICT) $(INC_CORE) -Icore/tests core/tests/test_bs_core_standin_wait_gpu.c $(TBIN)/core_test_harness.o $(TBIN)/test_core_pso_cache_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -lc++ -o $(TBIN)/test_bs_core_standin_wait_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_standin_wait_gpu

	@echo "=== [4/32] test_bs_core_gpu_bench (pure C23, MTL_DEBUG_LAYER=1) ==="
	$(CC) $(CFLAGS_STRICT) $(INC_CORE) -Icore/tests core/tests/test_bs_core_gpu_bench.c $(TBIN)/core_test_harness.o $(TBIN)/test_core_gpu_bench_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -lc++ -o $(TBIN)/test_bs_core_gpu_bench
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_gpu_bench

	@echo "=== [5/32] test_bs_window_gravity ==="
	$(CXX) $(OBJCXXFLAGS) $(INC_WINDOW) window/tests/test_bs_window_gravity.mm $(LIB_WIN) $(LIB_BELLOWS) $(LIB_MEM_HOST) $(FW_WINDOW) -o $(TBIN)/test_bs_window_gravity
	$(TBIN)/test_bs_window_gravity

	@echo "=== [6/32] test_bs_window_mainq_liveness + test_bs_window_overlay + test_bs_gamepad ==="
	$(CXX) $(OBJCXXFLAGS) $(INC_WINDOW) window/tests/test_bs_window_mainq_liveness.mm $(LIB_WIN) $(LIB_BELLOWS) $(LIB_MEM_HOST) $(FW_WINDOW) -o $(TBIN)/test_bs_window_mainq_liveness
	$(TBIN)/test_bs_window_mainq_liveness
	$(CXX) $(OBJCXXFLAGS) $(INC_WINDOW) window/tests/test_bs_window_overlay.mm $(LIB_WIN) $(LIB_BELLOWS) $(LIB_MEM_HOST) $(FW_WINDOW) -o $(TBIN)/test_bs_window_overlay
	$(TBIN)/test_bs_window_overlay
	$(CXX) $(OBJCXXFLAGS) $(INC_FORGE_HOST) window/tests/test_bs_gamepad.mm $(LIB_HOST) $(LIB_FORGE) $(LIB_SMELTER) $(LIB_TONGS) $(LIB_ANVIL) $(LIB_WIN) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_ALL) -o $(TBIN)/test_bs_gamepad
	$(TBIN)/test_bs_gamepad

	@echo "=== [7/17] test_bs_forge_host + test_bs_host_recomp_gpu + test_bs_host_doorways_gpu + test_bs_shopkeep_runner/launcher ==="
	$(CC) $(CFLAGS_STRICT) -Ianvil/contract $(INC_FORGE) forge/tests/test_bs_forge_host.c $(LIB_FORGE) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -lc++ -lm -o $(TBIN)/test_bs_forge_host
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_forge_host
	$(CC) $(CFLAGS_STRICT) -dynamiclib $(INC_FORGE_HOST) -Ismelter/contract shopkeep/host/tests/test_bs_recomp_plugin.c $(LIB_HOST_DYLIB) -Wl,-rpath,$(CURDIR)/$(BUILD) -o $(TBIN)/libtest_bs_recomp_plugin.dylib
	@rm -rf "$(TBIN)/patrons/recomp_demo.patron" && mkdir -p "$(TBIN)/patrons/recomp_demo.patron/Contents/MacOS" "$(TBIN)/patrons/recomp_demo.patron/Contents/Resources"
	$(CC) $(CFLAGS_STRICT) -bundle $(INC_FORGE_HOST) -Ismelter/contract shopkeep/host/tests/test_bs_recomp_plugin.c $(LIB_HOST_DYLIB) -Wl,-rpath,$(CURDIR)/$(BUILD) -Wl,-exported_symbols_list,casts/src/bs_cast_entry.exp -o "$(TBIN)/patrons/recomp_demo.patron/Contents/MacOS/recomp_demo"
	@printf '<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">\n<plist version="1.0"><dict><key>CFBundleIdentifier</key><string>com.blacksmith.patron.recomp_demo</string><key>CFBundleName</key><string>recomp_demo</string><key>CFBundleExecutable</key><string>recomp_demo</string><key>CFBundlePackageType</key><string>BNDL</string><key>CFBundleShortVersionString</key><string>0.1.0</string><key>CFBundleVersion</key><string>0</string></dict></plist>\n' > "$(TBIN)/patrons/recomp_demo.patron/Contents/Info.plist"
	@printf 'schema = 1\nstem = recomp_demo\ntitle = Test Recomp Demo Patron\nversion = 0.1.0.0\nsdk_abi = 1\nmin_sdk_version = %s\nexec = recomp_demo\nprovides = feature.recomp_demo,guest.rpc.recomp_demo\n' "$(BS_VER_STRING)" > "$(TBIN)/patrons/recomp_demo.patron/Contents/Resources/manifest.conf"
	@codesign --force --deep --sign - "$(TBIN)/patrons/recomp_demo.patron" >/dev/null 2>&1
	$(CC) $(CFLAGS_STRICT) $(INC_FORGE_HOST) -Ismelter/contract shopkeep/host/tests/test_bs_host_recomp_gpu.c $(LIB_HOST_DYLIB) -Wl,-rpath,$(CURDIR)/$(BUILD) -o $(TBIN)/test_bs_host_recomp_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_host_recomp_gpu $(TBIN)/libtest_bs_recomp_plugin.dylib $(TBIN)/patrons
	$(CC) $(CFLAGS_STRICT) $(INC_FORGE_HOST) -Ismelter/contract -Itongs/contract shopkeep/host/tests/test_bs_host_doorways_gpu.c $(LIB_HOST) $(LIB_FORGE) $(LIB_SMELTER) $(LIB_TONGS) $(LIB_ANVIL) $(LIB_CASTS) $(LIB_WIN) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_ALL) -lc++ -lm -o $(TBIN)/test_bs_host_doorways_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_host_doorways_gpu
	$(CC) $(CFLAGS_STRICT) $(INC_SHOPKEEP_RUNNER) shopkeep/runner/tests/test_bs_shopkeep_runner.c $(LIB_SHOPKEEP_RUNNER) $(LIB_BELLOWS) -o $(TBIN)/test_bs_shopkeep_runner
	$(TBIN)/test_bs_shopkeep_runner
	$(CC) $(CFLAGS_STRICT) $(INC_SHOPKEEP_RUNNER) shopkeep/runner/tests/test_bs_shopkeep_launcher.c $(LIB_SHOPKEEP_RUNNER) $(LIB_BELLOWS) -lpthread -o $(TBIN)/test_bs_shopkeep_launcher
	$(TBIN)/test_bs_shopkeep_launcher $(RUNNER_CLI)
	$(CC) $(CFLAGS_STRICT) $(INC_FORGE_HOST) shopkeep/runner/tests/test_bs_shopkeep_hotkeys.c $(LIB_HOST_DYLIB) -Wl,-rpath,$(CURDIR)/$(BUILD) -o $(TBIN)/test_bs_shopkeep_hotkeys
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_shopkeep_hotkeys
	$(CC) $(CFLAGS_STRICT) $(INC_FORGE_HOST) shopkeep/runner/tests/test_bs_shopkeep_config.c $(LIB_HOST_DYLIB) -Wl,-rpath,$(CURDIR)/$(BUILD) -o $(TBIN)/test_bs_shopkeep_config
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_shopkeep_config
	$(CC) $(CFLAGS_STRICT) $(INC_FORGE_HOST) shopkeep/runner/tests/test_bs_shopkeep_version.c $(LIB_HOST_DYLIB) -Wl,-rpath,$(CURDIR)/$(BUILD) -o $(TBIN)/test_bs_shopkeep_version
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_shopkeep_version $(TBIN)/patrons/recomp_demo.patron

	@echo "=== [8/17] test-tongs-run + test-anvil-run + test-casts-run (MTL_DEBUG_LAYER=1) ==="
	@$(MAKE) --no-print-directory test-tongs-run
	@$(MAKE) --no-print-directory test-anvil-run
	@$(MAKE) --no-print-directory test-casts-run

	@echo "=== [9/17] test-smelter-run (Guest-Blind Smelter) ==="
	@$(MAKE) --no-print-directory test-smelter-run

	@echo "=== [10/17] test_bs_forge_ingress_gpu --zero-patron + test_bs_wine_unixlib --patron-rpc-only (MTL_DEBUG_LAYER=1) ==="
	$(CC) $(CFLAGS_STRICT) $(INC_FORGE_INGRESS) shopkeep/ingress/tests/test_bs_forge_ingress_gpu.c $(LIB_INGRESS) $(LIB_HOST_DYLIB) -framework CoreGraphics -framework CoreFoundation -Wl,-rpath,$(CURDIR)/$(BUILD) -o $(TBIN)/test_bs_forge_ingress_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_forge_ingress_gpu --zero-patron --rpc-patrons-dir $(TBIN)/patrons
	$(CC) $(CFLAGS_STRICT) $(INC_WINE_UNIXLIB) wine/tests/test_bs_wine_unixlib.c $(LIB_MEM_HOST) -o $(TBIN)/test_bs_wine_unixlib
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_wine_unixlib --patron-rpc-only $(WINE_SO) $(TBIN)/patrons

	@echo "=== [11/17] test_steam_tool (PE probe + display seed + wineblacksmith staging) ==="
	./steam-tool/test_steam_tool.sh

	@echo "=== [12/17] test_bs_surface_window (pure C23 sealed native macOS surface window) ==="
	$(CC) $(CFLAGS_STRICT) $(INC_WINDOW) window/tests/test_bs_surface_window.c $(LIB_WIN) $(LIB_BELLOWS) $(LIB_MEM_HOST) $(FW_WINDOW) -lc++ -o $(TBIN)/test_bs_surface_window
	$(TBIN)/test_bs_surface_window

	@echo "=== [13/17] test_darwin_msync (pure C23 sealed macOS shared-memory NT sync engine) ==="
	$(CC) $(CFLAGS_STRICT) -Iwine/msync $(INC_BELLOWS) wine/msync/test_darwin_msync.c $(LIB_MSYNC) $(LIB_MEM_HOST) -lpthread -o $(TBIN)/test_darwin_msync
	$(TBIN)/test_darwin_msync

	@echo "=== [14/17] test_bs_core_metal4_ext + test_bs_core_hw_scope_gpu + test_bs_core_render_gpu + snapshot + overlay_channel (MTL_DEBUG_LAYER=1) ==="
	$(CXX) $(OBJCXXFLAGS) $(INC_CORE) -Icore/tests core/tests/test_bs_core_metal4_ext.mm $(TBIN)/core_test_harness.o $(TBIN)/test_core_m4ext_air.o $(TBIN)/test_core_m4ext_bin_air.o $(TBIN)/test_core_m4ext_stitch_air.o $(TBIN)/test_m4_core_ext_log_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -o $(TBIN)/test_bs_core_metal4_ext
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_metal4_ext
	$(CC) $(CFLAGS_STRICT) $(INC_CORE) -Icore/tests core/tests/test_bs_core_hw_scope_gpu.c $(TBIN)/core_test_harness.o $(TBIN)/test_core_m4ext_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -o $(TBIN)/test_bs_core_hw_scope_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_hw_scope_gpu
	$(CXX) $(OBJCXXFLAGS) $(INC_CORE) -Icore/tests core/tests/test_bs_core_render_gpu.mm $(TBIN)/core_test_harness.o $(TBIN)/test_core_render_air.o $(TBIN)/test_core_render_f6_vs_air.o $(TBIN)/test_core_render_f6_vs2_air.o $(TBIN)/test_core_render_f6_fs_air.o $(TBIN)/test_m4_core_render_tensor_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -o $(TBIN)/test_bs_core_render_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_render_gpu
	$(CXX) $(OBJCXXFLAGS) $(INC_CORE) -Icore/tests core/tests/test_bs_core_snapshot_inspect_gpu.mm $(TBIN)/core_test_harness.o $(TBIN)/test_core_snapshot_air.o $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_CORE) -o $(TBIN)/test_bs_core_snapshot_inspect_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_snapshot_inspect_gpu
	$(CXX) $(OBJCXXFLAGS) $(INC_CORE) -Icore/tests $(INC_WINDOW) core/tests/test_bs_core_overlay_channel.mm $(TBIN)/core_test_harness.o $(LIB_WIN) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_ALL) -o $(TBIN)/test_bs_core_overlay_channel
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_core_overlay_channel

	@echo "=== [15/15] test_core_polish_gpu + test_bs_ingress_postfx_gpu (Core Lane 5 + forge.polish.v1 + Ingress 80..88 + Host Env/F9, MTL_DEBUG_LAYER=1) ==="
	$(CC) $(CFLAGS_STRICT) $(INC_FORGE_HOST) core/tests/test_core_polish_gpu.c $(TBIN)/test_core_polish_custom_air.o $(LIB_HOST) $(LIB_FORGE) $(LIB_SMELTER) $(LIB_TONGS) $(LIB_ANVIL) $(LIB_CASTS) $(LIB_WIN) $(LIB_CORE) $(LIB_NIBBLER) $(LIB_BELLOWS) $(FW_ALL) -lc++ -o $(TBIN)/test_core_polish_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_core_polish_gpu
	$(CC) $(CFLAGS_STRICT) -Ishopkeep/ingress/include -Ishopkeep/host/include -Ianvil/contract $(INC_FORGE) $(INC_WINDOW) shopkeep/ingress/tests/test_bs_ingress_postfx_gpu.c $(LIB_INGRESS) $(LIB_HOST_DYLIB) -Wl,-rpath,$(CURDIR)/$(BUILD) -o $(TBIN)/test_bs_ingress_postfx_gpu
	MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_ingress_postfx_gpu

	@echo "=== ALL STANDALONE 0-PATRON 0-APP BLACKSMITH C4 ARCHITECTURAL AUDIT + TEST SUITES PASSED ==="

# Full external-Patron integration verification (requires BLACKSMITH_PATRONS_DIR containing built .patron bundles)
test-with-patrons: audit | $(TBIN)
	@if [ -z "$(BLACKSMITH_PATRONS_DIR)" ] || [ ! -d "$(BLACKSMITH_PATRONS_DIR)/vk.patron" ]; then \
		echo "[FAIL] test-with-patrons requires BLACKSMITH_PATRONS_DIR=/path/to/patrons (containing vk.patron, display.patron, gdi.patron, etc.)"; exit 1; \
	fi
	@echo "=== [EXTERNAL PATRONS 1/4] test_bs_forge_ingress_gpu (Full T0..T14 with external Patrons, MTL_DEBUG_LAYER=1) ==="
	$(CC) $(CFLAGS_STRICT) $(INC_FORGE_INGRESS) shopkeep/ingress/tests/test_bs_forge_ingress_gpu.c $(LIB_INGRESS) $(LIB_HOST_DYLIB) -framework CoreGraphics -framework CoreFoundation -Wl,-rpath,$(CURDIR)/$(BUILD) -o $(TBIN)/test_bs_forge_ingress_gpu
	BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_forge_ingress_gpu
	@echo "=== [EXTERNAL PATRONS 2/4] test_bs_wine_unixlib (dlopen bs_forge_ingress.so, MTL_DEBUG_LAYER=1) ==="
	$(CC) $(CFLAGS_STRICT) $(INC_WINE_UNIXLIB) wine/tests/test_bs_wine_unixlib.c $(LIB_MEM_HOST) -o $(TBIN)/test_bs_wine_unixlib
	BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_wine_unixlib $(WINE_SO)
	@echo "=== [EXTERNAL PATRONS 3/4] test_bs_gdi_window_host (GDI_ONLY -> native macOS NSWindow, MTL_DEBUG_LAYER=1) ==="
	$(CXX) $(OBJCXXFLAGS) $(INC_FORGE_GDI_HOST) shopkeep/ingress/tests/test_bs_gdi_window_host.mm $(LIB_INGRESS) $(LIB_HOST_DYLIB) -framework AppKit -framework CoreGraphics -framework QuartzCore -Wl,-rpath,$(CURDIR)/$(BUILD) -o $(TBIN)/test_bs_gdi_window_host
	BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 $(TBIN)/test_bs_gdi_window_host
	@echo "=== [EXTERNAL PATRONS 4/4] test-icd-run (Native Khronos Vulkan 1.4 ICD + VK_LAYER_KHRONOS_validation, MTL_DEBUG_LAYER=1) ==="
	@$(MAKE) --no-print-directory test-icd-run BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)"
	@echo "=== ALL EXTERNAL-PATRON INTEGRATION SUITES PASSED ==="

audit: all sdk-payload runtime
	@echo "=== Blacksmith Architectural Hardening Audit ==="
	@if grep -rnE '(hal|hal1|hal2|hal_v1|hal_v2|core_hal|v1|v2)->(create_heap|create_texture_on_heap|create_buffer_on_heap|heap_texture_size_align|heap_buffer_size_align|heap_alloc_range|create_buffer|create_texture|buffer_contents|update_buffer|create_sparse_)|->(create_texture_on_heap|create_buffer_on_heap|heap_texture_size_align|heap_buffer_size_align|create_buffer|create_texture|buffer_contents|update_buffer)\(' \
	             nibbler/ smelter/ tongs/ anvil/ casts/ forge/ shopkeep/ wine/ window/ | grep -v '/tests/'; then \
		echo "[FAIL] Gate A1: direct legacy HAL GPU memory/heap/buffer/texture bypass outside core/!"; exit 1; \
	fi
	@if grep -rnE '(^|[^A-Za-z0-9_])(bs_core_create_(buffer|texture|heap)|memcpy|memmove|memset|malloc|calloc|realloc|free)[[:space:]]*\(' \
	             nibbler/ smelter/ tongs/ anvil/ casts/ forge/ shopkeep/ tools/bs_tool_shopkeep_runner.c | grep -v '/tests/'; then \
		echo "[FAIL] Gate A1b: raw memcpy/memmove/memset/malloc/calloc/realloc/free or bs_core_create_* bypassing bs_mem outside core/bellows!"; exit 1; \
	fi
	@echo "[PASS] Gate A1: 0 direct GPU memory/heap/buffer/texture bypasses outside core/ and 0 raw libc mem/heap calls across all non-Bellows C4 boxes"
	@if grep -rnE '(hal_v2|v2|hal2)->fx_create|->enc_fx_encode|->fx_encode|->pfx_execute|->pfx_execute_takeover|->pfx_run_alias_selftest' nibbler/ smelter/ tongs/ casts/ forge/ shopkeep/ wine/ window/ | grep -v '/tests/'; then \
		echo "[FAIL] Gate A2: direct MetalFX/PostFX GPU execute bypass outside core_polish/anvil!"; exit 1; \
	fi
	@echo "[PASS] Gate A2: 0 direct MetalFX/PostFX GPU execute bypasses outside core_polish/anvil (Rev 25 [A1])"
	@if grep -rn -e '->enc_barrier' -e '->enc_stage_barrier' -e '->enc_intrapass_barrier' -e '->enc_producer_barrier' \
	             -e '->enc_blit_copy' -e '->enc_upload_buffer' -e '->enc_copy_tex_bounce' -e '->enc_begin_pass' -e '->enc_end_pass' \
	             -e '->enc_set_tile_pso' -e '->enc_dispatch_tile' -e '->enc_get_tile_size' \
	             nibbler/ smelter/ tongs/ casts/ forge/ shopkeep/ wine/ window/ | grep -v '/tests/'; then \
		echo "[FAIL] Gate A3: direct barrier/pass/tile/blit bypass outside anvil/!"; exit 1; \
	fi
	@echo "[PASS] Gate A3: 0 direct barrier/pass/tile/blit bypasses outside anvil/"
	@if grep -rn 'metal_stdlib' smelter/src/; then \
		echo "[FAIL] Gate A4b: inline MSL string inside smelter/src/!"; exit 1; \
	fi
	@if grep -rnE '\b(spvc_|libspirv-cross|spirv_cross)\b' smelter/ forge/ shopkeep/ core/ wine/ window/ tools/; then \
		echo "[FAIL] Gate A4c: SPIRV-Cross symbol or library reference detected!"; exit 1; \
	fi
	@if ls -d app patrons forge/engines forge/engines/forge_ir forge/engines/forge_mir forge/engines/forge_ffp forge/engines/forge_directair forge/engines/forge_desc forge/engines/forge_rg forge/engines/forge_upscale forge/engines/forge_postfx forge/engines/forge_volumetrics forge/subsys_* forge/host forge/ingress >/dev/null 2>&1; then \
		echo "[FAIL] Gate A4d: forbidden app/, patrons/, or deleted legacy forge/{engines,subsys_*,host,ingress} directory still present!"; exit 1; \
	fi
	@if grep -rnE '0x07230203|\b(SpvOp|SpvLowerer|SpvCursor|p_vk_kit_spirv)\b' smelter/; then \
		echo "[FAIL] Gate A4e: SPIR-V or p_vk_kit_spirv contamination detected inside guest-blind smelter/!"; exit 1; \
	fi
	@echo "[PASS] Gate A4: 0 inline MSL in smelter, 0 SPIR-V in guest-blind smelter/, 0 SPIRV-Cross refs, 0 in-tree app/patrons/ or legacy forge/{engines,subsys_*,host,ingress}"
	@if grep -nE '^(INC_SUBSYS|INC_PATRONS|INC_ENGINES|INC_VK_PE|CFLAGS_ENGINE)[[:space:]]*:?=' Makefile; then \
		echo "[FAIL] Gate A5: kitchen-sink include var or non-Werror CFLAGS_ENGINE in Makefile!"; exit 1; \
	fi
	@if grep -nE '^[[:space:]]*(CFLAGS_|[[:space:]]*\$\((CC|MINGW)).*-std=c(89|90|99|11|17)' Makefile; then \
		echo "[FAIL] Gate A5: legacy pre-C23 -std= flag detected in Makefile!"; exit 1; \
	fi
	@python3 -c 'import re, sys; \
exec("""txt = re.sub(r"\\\\\\n[ \\t]*", " ", open("Makefile").read())\nraw = {m.group(1): m.group(2) for m in re.finditer(r"^([A-Z0-9_]*FLAGS[A-Z0-9_]*)[ \\t]*:?=[ \\t]*(.*)", txt, re.M)}\nassert len(raw) >= 9, f"[FAIL] Gate A5: vacuous compile-flag scan ({len(raw)} vars)"\ndef exp(k, seen):\n return "" if k in seen or k not in raw else raw[k] + " " + " ".join(exp(r, seen|{k}) for r in re.findall(r"\\$$\\(([A-Z0-9_]+)\\)", raw[k]))\nbad = [k for k in sorted(raw) if "-Werror" not in exp(k, set()) and "-warnings-as-errors" not in exp(k, set())]\nif bad: sys.exit(f"[FAIL] Gate A5: compile flag variable(s) missing -Werror/-warnings-as-errors: {bad}")""")'
	@echo "[PASS] Gate A5: 0 kitchen-sink include vars, 100% -std=c23, and 100% -Werror/-warnings-as-errors across all Makefile flag sets"
	@if nm -m $(BELLOWS_OBJS) $(NIBBLER_OBJS) $(SMELTER_OBJS) $(TONGS_OBJS) $(ANVIL_OBJS) $(CASTS_OBJS) $(CAST_PLUGIN_OBJ) $(CAST_ENTRY_OBJS) $(CORE_M_OBJS) $(CORE_C_OBJS) $(WIN_OBJS) $(FORGE_OBJS) $(HOST_OBJS) $(INGRESS_OBJS) $(RUNNER_OBJS) $(OBJ)/bs_shopkeep_display_seed.o $(VK_ICD_OBJS) $(OBJ)/icd_khronos_darwin.o $(OBJ)/tool_bs_tool_shopkeep_runner.o 2>/dev/null \
	    | grep -E '__DATA,__(data|bss|common)' | grep -v '__DATA,__const' \
	    | grep -v '__OBJC_PROTOCOL_' | grep -v 'non-external ltmp' \
	    | grep -vE ' (_OBJC_(META)?CLASS_\$$__TtC|_\$$s[A-Za-z0-9_]+(CMf|CMm|CN|ML|Md|WL|McMK|Mf|Mc|Mn|Mp|WV|vpWvd)$$)'; then \
		echo "[FAIL] Gate A6a: Rule-6 mutable global detected!"; exit 1; \
	fi
	@icd_exp=$$(nm -gU $(VK_ICD_DYLIB) | awk '{print $$3}' | sort); \
	want_exp=$$(printf '_vk_icdGetInstanceProcAddr\n_vk_icdGetPhysicalDeviceProcAddr\n_vk_icdNegotiateLoaderICDInterfaceVersion'); \
	if [ "$$icd_exp" != "$$want_exp" ]; then \
		echo "[FAIL] Gate A6b: blacksmith_vk_icd.bsmith exported symbol mismatch:"; echo "$$icd_exp"; exit 1; \
	fi
	@for d in $(CAST_DYLIBS); do \
		if [ ! -f "$$d" ]; then echo "[FAIL] Gate A6c: missing Cast plugin $$d"; exit 1; fi; \
		pexp=$$(nm -gU "$$d" | awk '{print $$3}' | sort); \
		if [ "$$pexp" != "_bs_forge_plugin_get_abi_v1" ]; then \
			echo "[FAIL] Gate A6c: $$d exported symbol mismatch (must export strictly _bs_forge_plugin_get_abi_v1):"; echo "$$pexp"; exit 1; \
		fi; \
		pbad=$$(otool -L "$$d" | tail -n +2 | grep -vE '^[[:space:]]*(/System/|/usr/lib/|@rpath/|@loader_path/)' || true); \
		if [ -n "$$pbad" ]; then echo "[FAIL] Gate A6c: non-system dylib in $$d: $$pbad"; exit 1; fi; \
	done
	@kh_exp=$$(nm -gU $(VK_KHRONOS_DYLIB) | awk '{print $$3}' | sort); \
	if [ "$$kh_exp" != "_bs_vk_khronos_get_factory_v1" ]; then \
		echo "[FAIL] Gate A6d: blacksmith_vk_khronos.bsmith exported symbol mismatch:"; echo "$$kh_exp"; exit 1; \
	fi
	@kh_bad=$$(otool -L $(VK_KHRONOS_DYLIB) | tail -n +2 | grep -vE '^[[:space:]]*(@rpath/blacksmith_vk_khronos\.bsmith|/usr/lib/libSystem\.B\.dylib)' || true); \
	if [ -n "$$kh_bad" ]; then \
		echo "[FAIL] Gate A6d: blacksmith_vk_khronos.bsmith must link strictly libSystem.B.dylib:"; echo "$$kh_bad"; exit 1; \
	fi
	@if nm -u $(VK_KHRONOS_DYLIB) | grep -E '_bs_ingress_rt_|_bs_host_|_bs_core_|_MTL|_OBJC_'; then \
		echo "[FAIL] Gate A6d: blacksmith_vk_khronos.bsmith must be engine/Metal-free!"; exit 1; \
	fi
	@echo "[PASS] Gate A6: 0 Rule-6 mutable globals (bellows/nibbler/smelter/tongs/anvil/casts/core/window/forge/shopkeep/vk-icd/vk-khronos), 3 ICD v7 exports, 1 engine-free Khronos bridge export, and 1/1 Cast .bsmith exports strictly _bs_forge_plugin_get_abi_v1"
	@if find abi bellows/contract nibbler/contract smelter/contract tongs/contract anvil/contract casts/contract core/include core/contract window/include forge shopkeep wine/include wine/vk_pe wine/vk_icd -name '*.h' -not -path '*/tests/*' -print0 \
	    | xargs -0 grep -nE '^[[:space:]]*static[[:space:]]+(inline[[:space:]]+)?[A-Za-z_]'; then \
		echo "[FAIL] Gate A7a: static/static inline function in pure C23 header!"; exit 1; \
	fi
	@if grep -rn 'MTLF_VK_' core/src window/src \
	    || grep -rn 'GameController/' window/include window/src/*.h forge/ shopkeep/ wine/ 2>/dev/null; then \
		echo "[FAIL] Gate A7b: cross-layer Vulkan/Window/GameController header leakage detected!"; exit 1; \
	fi
	@python3 -c 'import glob, json, os, re, subprocess, sys; \
exec("""hdrs = sorted(glob.glob("abi/*.h"))\nif len(hdrs) < 14: sys.exit(f"[FAIL] Gate A7c: expected >=14 abi/*.h headers, found {len(hdrs)}")\nallowed = {"<stdint.h>", "<stddef.h>", "<stdbool.h>"}\nabi_sibs = {f"\\"{os.path.basename(p)}\\"" for p in hdrs}\nabi_edges = {os.path.basename(p): set() for p in hdrs}\nerrs = []\nfor h in hdrs:\n txt = open(h).read(); hb = os.path.basename(h)\n for ln, line in enumerate(txt.splitlines(), 1):\n  m = re.match(r"^[ \\t]*#[ \\t]*(include|import)[ \\t]*([<\\\"][^>\\\"]+[>\\\"])", line)\n  if m:\n   if m.group(1) != "include" or (m.group(2) not in allowed and m.group(2) not in abi_sibs):\n    errs.append(f"{h}:L{ln}: forbidden include/import {m.group(0).strip()} (only <stdint.h>/<stddef.h>/<stdbool.h> or sibling bs_abi_*.h)")\n   elif m.group(2) in abi_sibs:\n    abi_edges[hb].add(m.group(2).strip("\\""))\n r = subprocess.run(["clang", "-arch", "arm64", "-std=c23", "-Wall", "-Wextra", "-Werror", "-Iabi", "-x", "c", "-fsyntax-only", h], capture_output=True, text=True)\n if r.returncode != 0: errs.append(f"{h}: standalone C23 parse failed:\\n{r.stderr.strip()}"); continue\n r2 = subprocess.run(["clang", "-arch", "arm64", "-std=c23", "-Iabi", "-x", "c", "-Xclang", "-ast-dump=json", "-fsyntax-only", h], capture_output=True, text=True)\n if r2.returncode != 0: errs.append(f"{h}: AST dump failed"); continue\n ast = json.loads(r2.stdout)\n abs_h = os.path.abspath(h); cur_file = ""\n for node in ast.get("inner", []):\n  loc = node.get("loc", {})\n  if "file" in loc: cur_file = loc["file"]\n  elif "expansionLoc" in loc and "file" in loc["expansionLoc"]: cur_file = loc["expansionLoc"]["file"]\n  if os.path.abspath(cur_file) != abs_h and cur_file != h: continue\n  if node.get("kind") in ("FunctionDecl", "VarDecl"):\n   errs.append(f"{h}: forbidden {node.get(\"kind\")} `{node.get(\"name\", \"?\")}` (abi/ holds 0 functions and 0 state)")\nvis = {}\ndef abi_dfs(u):\n vis[u] = 1\n for v in sorted(abi_edges[u]):\n  if vis.get(v) == 1: errs.append(f"abi/{u}: cyclic sibling include -> abi/{v}")\n  elif vis.get(v, 0) == 0: abi_dfs(v)\n vis[u] = 2\nfor n in sorted(abi_edges):\n if vis.get(n, 0) == 0: abi_dfs(n)\nif errs: sys.exit("[FAIL] Gate A7c: abi/ purity violation:\\n  " + "\\n  ".join(errs))\nbhdrs = sorted(glob.glob("bellows/contract/*.h"))\nif len(bhdrs) < 9: sys.exit(f"[FAIL] Gate A7d: expected >=9 bellows/contract/*.h headers, found {len(bhdrs)}")\nfor h in bhdrs:\n r = subprocess.run(["clang", "-arch", "arm64", "-std=c23", "-Wall", "-Wextra", "-Werror", "-x", "c", "-fsyntax-only", "-Ibellows/contract", "-Iabi", h], capture_output=True, text=True)\n if r.returncode != 0: errs.append(f"{h}: standalone C23 parse failed:\\n{r.stderr.strip()}")\nnhdrs = sorted(glob.glob("nibbler/contract/*.h"))\nif len(nhdrs) < 2: sys.exit(f"[FAIL] Gate A7d: expected >=2 nibbler/contract/*.h headers, found {len(nhdrs)}")\nfor h in nhdrs:\n r = subprocess.run(["clang", "-arch", "arm64", "-std=c23", "-Wall", "-Wextra", "-Werror", "-x", "c", "-fsyntax-only", "-Inibbler/contract", "-Ibellows/contract", "-Iabi", h], capture_output=True, text=True)\n if r.returncode != 0: errs.append(f"{h}: standalone C23 parse failed:\\n{r.stderr.strip()}")\nshdrs = sorted(glob.glob("smelter/contract/*.h"))\nif len(shdrs) < 1: sys.exit(f"[FAIL] Gate A7d: expected >=1 smelter/contract/*.h headers, found {len(shdrs)}")\nfor h in shdrs:\n r = subprocess.run(["clang", "-arch", "arm64", "-std=c23", "-Wall", "-Wextra", "-Werror", "-x", "c", "-fsyntax-only", "-Ismelter/contract", "-Inibbler/contract", "-Ibellows/contract", "-Iabi", h], capture_output=True, text=True)\n if r.returncode != 0: errs.append(f"{h}: standalone C23 parse failed:\\n{r.stderr.strip()}")\nthdrs = sorted(glob.glob("tongs/contract/*.h"))\nif len(thdrs) < 1: sys.exit(f"[FAIL] Gate A7d: expected >=1 tongs/contract/*.h headers, found {len(thdrs)}")\nfor h in thdrs:\n r = subprocess.run(["clang", "-arch", "arm64", "-std=c23", "-Wall", "-Wextra", "-Werror", "-x", "c", "-fsyntax-only", "-Itongs/contract", "-Ibellows/contract", "-Iabi", h], capture_output=True, text=True)\n if r.returncode != 0: errs.append(f"{h}: standalone C23 parse failed:\\n{r.stderr.strip()}")\nfor tf in sorted(glob.glob("tongs/contract/*.h") + glob.glob("tongs/src/*.c")):\n for ln, line in enumerate(open(tf).read().splitlines(), 1):\n  if re.match(r"^[ \\t]*#[ \\t]*(include|import)[ \\t]*[<\\\"](bs_core\\.h|bs_mem\\.h|bs_core_resource_contract\\.h|bs_forge\\.h)[>\\\"]", line):\n   errs.append(f"{tf}:L{ln}: forbidden upward/Core-facade include `{line.strip()}`")\nahdrs = sorted(glob.glob("anvil/contract/*.h"))\nif len(ahdrs) < 2: sys.exit(f"[FAIL] Gate A7d: expected >=2 anvil/contract/*.h headers, found {len(ahdrs)}")\nfor h in ahdrs:\n r = subprocess.run(["clang", "-arch", "arm64", "-std=c23", "-Wall", "-Wextra", "-Werror", "-x", "c", "-fsyntax-only", "-Ianvil/contract", "-Ibellows/contract", "-Iabi", h], capture_output=True, text=True)\n if r.returncode != 0: errs.append(f"{h}: standalone C23 parse failed:\\n{r.stderr.strip()}")\nfor af in sorted(glob.glob("anvil/contract/*.h") + glob.glob("anvil/src/*.h") + glob.glob("anvil/src/*.c")):\n for ln, line in enumerate(open(af).read().splitlines(), 1):\n  if re.match(r"^[ \\t]*#[ \\t]*(include|import)[ \\t]*[<\\\"](bs_core\\.h|bs_mem\\.h|bs_core_resource_contract\\.h|bs_core_shader_contract\\.h|bs_forge\\.h)[>\\\"]", line):\n   errs.append(f"{af}:L{ln}: forbidden upward/Core-facade include `{line.strip()}`")\nchdrs = sorted(glob.glob("casts/contract/*.h"))\nif len(chdrs) < 1: sys.exit(f"[FAIL] Gate A7d: expected >=1 casts/contract/*.h headers, found {len(chdrs)}")\nfor h in chdrs:\n r = subprocess.run(["clang", "-arch", "arm64", "-std=c23", "-Wall", "-Wextra", "-Werror", "-x", "c", "-fsyntax-only", "-Icasts/contract", "-Ianvil/contract", "-Ibellows/contract", "-Iabi", h], capture_output=True, text=True)\n if r.returncode != 0: errs.append(f"{h}: standalone C23 parse failed:\\n{r.stderr.strip()}")\nfor cf in sorted(glob.glob("casts/contract/*.h") + glob.glob("casts/src/*.c")):\n for ln, line in enumerate(open(cf).read().splitlines(), 1):\n  if re.match(r"^[ \\t]*#[ \\t]*(include|import)[ \\t]*[<\\\"](bs_core\\.h|bs_core_abi\\.h|bs_mem\\.h|bs_core_[a-z_]+_contract\\.h|bs_anvil\\.h|bs_forge\\.h)[>\\\"]", line):\n   errs.append(f"{cf}:L{ln}: forbidden Core/Anvil-internal/upward include in casts/ `{line.strip()}`")\nfhdrs = sorted(glob.glob("forge/contract/*.h"))\nif len(fhdrs) < 12: sys.exit(f"[FAIL] Gate A7d: expected >=12 forge/contract/*.h headers, found {len(fhdrs)}")\nfor h in fhdrs:\n r = subprocess.run(["clang", "-arch", "arm64", "-std=c23", "-Wall", "-Wextra", "-Werror", "-x", "c", "-fsyntax-only", "-Iforge/contract", "-Ismelter/contract", "-Itongs/contract", "-Ianvil/contract", "-Icore/include", "-Ibellows/contract", "-Iabi", h], capture_output=True, text=True)\n if r.returncode != 0: errs.append(f"{h}: standalone C23 parse failed:\\n{r.stderr.strip()}")\nnm = subprocess.check_output(["nm", "-u", "$(LIB_BELLOWS)"], text=True)\nfor ln in nm.splitlines():\n s = ln.strip()\n if re.search(r"(_OBJC_|_objc_|_MTL|_bs_core_|_bs_nibbler_|_bs_log_|_core_(sync|resource|shader|cmd|polish|display)_)", s):\n  errs.append(f"$(LIB_BELLOWS): forbidden Metal/ObjC/upward symbol `{s}`")\nnm_nib = subprocess.check_output(["nm", "-u", "$(LIB_NIBBLER)"], text=True)\nfor ln in nm_nib.splitlines():\n s = ln.strip()\n if re.search(r"(_OBJC_|_objc_|_MTL|_bs_core_|_bs_window_|_bs_forge_|_core_(sync|resource|shader|cmd|polish|display)_)", s):\n  errs.append(f"$(LIB_NIBBLER): forbidden Metal/ObjC/upward symbol `{s}`")\nnm_sm = subprocess.check_output(["nm", "-u", "$(LIB_SMELTER)"], text=True)\nfor ln in nm_sm.splitlines():\n s = ln.strip()\n if re.search(r"(_OBJC_|_objc_|_MTL|_bs_core_|_bs_window_|_bs_forge_|_p_vk_kit_spirv_|_core_(sync|resource|shader|cmd|polish|display)_)", s):\n  errs.append(f"$(LIB_SMELTER): forbidden Metal/ObjC/Core/Kit/upward symbol `{s}`")\nnm_tg = subprocess.check_output(["nm", "-u", "$(LIB_TONGS)"], text=True)\nfor ln in nm_tg.splitlines():\n s = ln.strip()\n if re.search(r"(_OBJC_|_objc_|_MTL|_bs_core_|_bs_window_|_bs_forge_|_bs_mem_(buf|heap|tex)_|_p_vk_kit_spirv_|_bs_smelter_|_core_(resource|shader|display|polish)_)", s):\n  errs.append(f"$(LIB_TONGS): forbidden Metal/ObjC/Core-facade/upward symbol `{s}`")\nnm_an = subprocess.check_output(["nm", "-u", "$(LIB_ANVIL)"], text=True)\nfor ln in nm_an.splitlines():\n s = ln.strip()\n if re.search(r"(_OBJC_|_objc_|_MTL|_bs_core_|_bs_window_|_bs_forge_|_bs_mem_(buf|heap|tex)_|_p_vk_kit_spirv_|_bs_smelter_|_bs_tongs_|_core_(resource|shader|display)_)", s):\n  errs.append(f"$(LIB_ANVIL): forbidden Metal/ObjC/Core-facade/upward symbol `{s}`")\nnm_ca = subprocess.check_output(["nm", "-u", "$(LIB_CASTS)"], text=True)\nfor ln in nm_ca.splitlines():\n s = ln.strip()\n if re.search(r"(_OBJC_|_objc_|_MTL|_bs_core_|_bs_window_|_bs_forge_|_bs_mem_(buf|heap|tex)_|_p_vk_kit_spirv_|_bs_smelter_|_bs_tongs_|_bs_anvil_|_core_(sync|resource|shader|cmd|polish|display)_)", s):\n  errs.append(f"$(LIB_CASTS): forbidden Metal/ObjC/Core/Spine/upward symbol `{s}`")\nif errs: sys.exit("[FAIL] Gate A7d: bellows/nibbler/smelter/tongs/anvil/casts/forge isolation violation:\\n  " + "\\n  ".join(errs))\nprint(f"[PASS] Gate A7: 0 header static inline, 0 leaks, {len(hdrs)}/{len(hdrs)} abi/*.h pure C23, {len(bhdrs)} bellows + {len(nhdrs)} nibbler + {len(shdrs)} smelter + {len(thdrs)} tongs + {len(ahdrs)} anvil + {len(chdrs)} casts + {len(fhdrs)} forge contracts isolated (universal F-OS allowlist owned by Gate A27)")""")'
	@if grep -rnE 'vk_core_bridge\.h|vk_bridge_exec_' forge/ shopkeep/ core/ wine/ window/ \
	    || grep -rnE '\b(mtlf_port_|mtlf_store_|mtlf_bulk_|mtlf_handle_|MTLF_STORE_|MTLF_PORT_)' wine/vk_pe/ wine/vk_icd/; then \
		echo "[FAIL] Gate A8b: obsolete vk_core_bridge / vk_bridge_exec_ or mtlf_port/store shim reference!"; exit 1; \
	fi
	@echo "[PASS] Gate A8: 0 obsolete vk_core_bridge / mtlf_port / mtlf_store shim references"
	@if ls core/src/*.mm >/dev/null 2>&1; then \
		echo "[FAIL] Gate A9a: legacy Objective-C++ (.mm) file remains in core/src/ (Rev 25 Language Policy requires plain Objective-C .m MRC)!"; exit 1; \
	fi
	@for f in core/src/*.m core/src/*.c core/polish/*.c; do \
		lines=$$(wc -l < "$$f"); \
		if [ "$$lines" -gt 1800 ]; then \
			echo "[FAIL] Gate A9a: $$f has $$lines lines (ceiling: 1800)!"; exit 1; \
		fi; \
	done
	@if find core -type f -name '*.inc' | grep -q .; then \
		echo "[FAIL] Gate A9a: unity-include .inc file detected in core/!"; exit 1; \
	fi
	@if grep -rnE '\bgetenv\(' core/src/ core/polish/; then \
		echo "[FAIL] Gate A9b: direct getenv() in core/ (use bellows/contract/bs_bellows_os.h bs_os_getenv)!"; exit 1; \
	fi
	@if grep -nE '\b(retire_ring|flip_mag|cur_drawable|compile_libs|compile_lock|ts_recs|ts_heap|capture_active)\b' core/src/bs_core.m; then \
		echo "[FAIL] Gate A9c: leaked single-owner private field in bs_core.m!"; exit 1; \
	fi
	@if grep -rn 'mtlf_core' core/src/; then \
		echo "[FAIL] Gate A9d: stale mtlf_core reference in core/src/!"; exit 1; \
	fi
	@if grep -rnE 'new(BufferWithLength|TextureWithDescriptor|AccelerationStructure|TensorWithDescriptor)' core/src/ | grep -v -E '^core/src/bs_core_resource_[a-z_]+\.m:'; then \
		echo "[FAIL] Gate A9e: raw newBuffer/Texture/AccelerationStructure/Tensor outside bs_core_resource_*.m!"; exit 1; \
	fi
	@if grep -rn 'newHeapWithDescriptor' core/src/ | grep -v '^core/src/bs_core_resource_heap\.m:'; then \
		echo "[FAIL] Gate A9e: raw newHeapWithDescriptor outside bs_core_resource_heap.m!"; exit 1; \
	fi
	@if grep -rn 'newIndirectCommandBuffer' core/src/ | grep -v '^core/src/bs_core_command_icb\.m:'; then \
		echo "[FAIL] Gate A9e: raw newIndirectCommandBuffer outside bs_core_command_icb.m!"; exit 1; \
	fi
	@python3 -c 'import glob, subprocess, collections, sys; \
defs, uses = {}, collections.defaultdict(set); \
objs = sorted(glob.glob("build/obj/core_*.o")); \
[uses[o.split("/")[-1]].add(p[1]) if (len(p)==2 and p[0]=="U") else (defs.__setitem__(p[2], o.split("/")[-1]) if (len(p)>=3 and p[1] in ("T","S","D","B")) else None) for o in objs for line in subprocess.check_output(["nm","-g",o], text=True).splitlines() for p in [line.split()]]; \
edges = {n: {defs[s] for s in uses[n] if s in defs and defs[s] != n} for n in [o.split("/")[-1] for o in objs]}; \
idx, low, st, on, cnt, sccs = {}, {}, [], set(), [0], []; \
sys.setrecursionlimit(2000); \
exec("def sc(v):\n idx[v]=low[v]=cnt[0]; cnt[0]+=1; st.append(v); on.add(v)\n for w in edges[v]:\n  if w not in idx: sc(w); low[v]=min(low[v],low[w])\n  elif w in on: low[v]=min(low[v],idx[w])\n if low[v]==idx[v]:\n  c=[]\n  while True:\n   w=st.pop(); on.remove(w); c.append(w)\n   if w==v: break\n  if len(c)>1: sccs.append(c)\nfor n in edges:\n if n not in idx: sc(n)"); \
sys.exit(f"[FAIL] Gate A9f: core call cycles detected: {sccs}") if sccs else None'
	@if grep -nE 'NSData[[:space:]]+\*[[:space:]]*src|isEqualToData:|core_shader_lookup_opts' core/src/bs_core_shader_jobs.m; then \
		echo "[FAIL] Gate A9g: raw NSData *src pinning, spinlock isEqualToData:, or post-miss double archive lookup in bs_core_shader_jobs.m!"; exit 1; \
	fi
	@if grep -n 'DISPATCH_DATA_DESTRUCTOR_DEFAULT' core/src/bs_core_shader_build.m; then \
		echo "[FAIL] Gate A9g: copying DISPATCH_DATA_DESTRUCTOR_DEFAULT AIR buffer in bs_core_shader_build.m!"; exit 1; \
	fi
	@if grep -rnE '(add|remove)Allocation:' core/src/ | grep -v '^core/src/bs_core_resource_slots\.m:'; then \
		echo "[FAIL] Gate A9h: direct MTLResidencySet addAllocation:/removeAllocation: outside bs_core_resource_slots.m!"; exit 1; \
	fi
	@if grep -rnE '(\bcontents\]|\.contents\b)' core/src/*.m | grep -v '^core/src/bs_core_resource_slots\.m:'; then \
		echo "[FAIL] Gate A9i: raw MTLBuffer [buf contents] / buf.contents outside bs_core_resource_slots.m (use core_resource_buf_contents or core_resource_copy_buf_mapped)!"; exit 1; \
	fi
	@echo "[PASS] Gate A9: core/ clean (0 core/src/*.mm, all .m/.c <=1800L, 0 getenv, 0 leaked private fields, 0 mtlf_core, 0 raw internal bufs, 0 call cycles, 0 compile-cache/residency/raw-contents regressions)"
	@for f in $$(find bellows nibbler smelter tongs anvil casts forge shopkeep tools -type f \( -name '*.c' -o -name '*.cpp' -o -name '*.swift' \) -not -path '*/tests/*'); do \
		lines=$$(wc -l < "$$f"); \
		if [ "$$lines" -gt 1800 ]; then \
			echo "[FAIL] Gate A10a: $$f has $$lines lines (ceiling: 1800)!"; exit 1; \
		fi; \
	done
	@if find bellows nibbler smelter tongs anvil casts forge shopkeep tools -type f -name '*.inc' | grep -q .; then \
		echo "[FAIL] Gate A10a: unity-include .inc file detected in C4 production boxes!"; exit 1; \
	fi
	@if grep -rn 'getenv(' tongs/src/ anvil/src/ casts/src/; then \
		echo "[FAIL] Gate A10b: getenv() inside tongs/anvil/casts!"; exit 1; \
	fi
	@if grep -rn 'MTLF_VK_' tongs/src/ anvil/src/ casts/src/; then \
		echo "[FAIL] Gate A10c: MTLF_VK_ reference inside tongs/anvil/casts!"; exit 1; \
	fi
	@if grep -rn 'wayback/' forge/ shopkeep/; then \
		echo "[FAIL] Gate A10d: stale wayback/ reference in forge/shopkeep!"; exit 1; \
	fi
	@if grep -nE 'async_mtx|async_ring|workers\[' forge/src/bs_forge_internal.h; then \
		echo "[FAIL] Gate A10e: leaked async pool field in forge/src/bs_forge_internal.h!"; exit 1; \
	fi
	@python3 -c 'import glob, subprocess, collections, sys; \
defs, uses = {}, collections.defaultdict(set); \
objs = sorted(glob.glob("build/obj/smelter_*.o") + glob.glob("build/obj/tongs_*.o") + glob.glob("build/obj/anvil_*.o") + glob.glob("build/obj/casts_*.o") + glob.glob("build/obj/c_entry_*.o") + glob.glob("build/obj/forge_*.o") + glob.glob("build/obj/bs_shopkeep_*.o")); \
[uses[o.split("/")[-1]].add(p[1]) if (len(p)==2 and p[0]=="U") else (defs.__setitem__(p[2], o.split("/")[-1]) if (len(p)>=3 and p[1] in ("T","S","D","B")) else None) for o in objs for line in subprocess.check_output(["nm","-g",o], text=True).splitlines() for p in [line.split()]]; \
edges = {n: {defs[s] for s in uses[n] if s in defs and defs[s] != n} for n in [o.split("/")[-1] for o in objs]}; \
idx, low, st, on, cnt, sccs = {}, {}, [], set(), [0], []; \
sys.setrecursionlimit(2000); \
exec("def sc(v):\n idx[v]=low[v]=cnt[0]; cnt[0]+=1; st.append(v); on.add(v)\n for w in edges[v]:\n  if w not in idx: sc(w); low[v]=min(low[v],low[w])\n  elif w in on: low[v]=min(low[v],idx[w])\n if low[v]==idx[v]:\n  c=[]\n  while True:\n   w=st.pop(); on.remove(w); c.append(w)\n   if w==v: break\n  if len(c)>1: sccs.append(c)\nfor n in edges:\n if n not in idx: sc(n)"); \
sys.exit(f"[FAIL] Gate A10f: forge/spine/casts/shopkeep call cycles detected: {sccs}") if sccs else None'
	@if ls -d forge/subsys_* forge/host forge/ingress >/dev/null 2>&1; then \
		echo "[FAIL] Gate A10g: Patron/Shopkeep directory found inside forge/ (Shopkeep lives in shopkeep/, Patrons live in independent repos)!"; exit 1; \
	fi
	@if grep -rnE '\b(bs_core_hal_v[12](_t)?|core_hal(_v2)?|BS_FORGE_SERVICE_CORE_HAL_V2|bs_forge_(lookup|set_core)_hal_v2|bs_forge_core_wait_frame_done|bs_host_get_(hal_v1|hal_v2|mem))\b|#[[:space:]]*include[[:space:]]+"bs_mem\.h"' \
	        forge/ shopkeep/ smelter/ tongs/ anvil/ casts/ window/ tools/ \
	    || grep -nE '\bbs_core\b' forge/contract/bs_forge_services_contract.h; then \
		echo "[FAIL] Gate A10j: legacy Core HAL, bs_host_get_{hal_v1,hal_v2,mem}, bs_mem.h, or bs_core in bs_forge_services_contract.h outside core/!"; exit 1; \
	fi
	@echo "[PASS] Gate A10: forge/ clean (<=1800L, 0 spine/casts getenv/MTLF_VK_, 0 wayback/, opaque async, 0 call cycles, strict Spine/Casts/Forge/Shopkeep taxonomy, 0 legacy HAL/bs_mem.h outside core/)"
	@if grep -rnE '\b(usleep|nanosleep)\(' core/src/ core/polish/ tongs/src/ anvil/src/ casts/src/ forge/ shopkeep/ window/src/ wine/ --exclude-dir=tests --exclude='test_*.c'; then \
		echo "[FAIL] Gate A11a: polling usleep()/nanosleep() detected in production code!"; exit 1; \
	fi
	@if grep -rnE 'repeats:[[:space:]]*(YES|true)' window/src/; then \
		echo "[FAIL] Gate A11b: repeating NSTimer/Timer (repeats:YES / repeats: true) detected in window/src/!"; exit 1; \
	fi
	@if grep -rnE '\b(SwitchToThread|Sleep)\(' wine/vk_pe/ wine/vk_icd/; then \
		echo "[FAIL] Gate A11c: SwitchToThread()/Sleep() polling/spin-wait detected in wine/vk_pe/ or wine/vk_icd/!"; exit 1; \
	fi
	@if grep -rn 'pthread_cond_' core/src/ core/polish/ tongs/src/ anvil/src/ casts/src/ forge/src/ shopkeep/host/src/ shopkeep/ingress/src/ shopkeep/runner/src/; then \
		echo "[FAIL] Gate A11d: legacy pthread_cond_* detected in core/, tongs/, anvil/, casts/, forge/, or shopkeep/ (use bs_waitword_t from bs_bellows_futex.h)!"; exit 1; \
	fi
	@if grep -rn 'waitUntilCompleted' core/src/ core/polish/; then \
		echo "[FAIL] Gate A11e: blocking waitUntilCompleted detected in core/src/ or core/polish/ (use MTLSharedEvent + core_sync_wait_shared_event)!"; exit 1; \
	fi
	@if grep -rn 'pthread_mutex_' core/src/ core/polish/ tongs/src/ anvil/src/ casts/src/ forge/src/ shopkeep/host/src/ shopkeep/ingress/src/ shopkeep/runner/src/; then \
		echo "[FAIL] Gate A11f: legacy pthread_mutex_* detected in core/, tongs/, anvil/, casts/, forge/, or shopkeep/ (use 4-byte bs_lock_t from bs_bellows_lock.h)!"; exit 1; \
	fi
	@python3 -c 'import glob, re, sys; sys.path.insert(0, "scripts"); from audit_repo_hygiene import strip_code; \
files = sorted(f for p in ("smelter/src/*.cpp","smelter/src/*.hpp","smelter/contract/*.h","smelter/contract/*.hpp") for f in glob.glob(p)); \
assert len(files) >= 15, f"[FAIL] Gate A11f: vacuous std::mutex scan ({len(files)} files)"; \
cnt = sum(len(re.findall(r"\bstd::mutex\b", strip_code(open(f).read()))) for f in files); \
cap = 0; \
sys.exit(f"[FAIL] Gate A11f: std::mutex count in smelter/ is {cnt} (exact ratchet cap={cap}; use bellows/contract/bs_bellows_lock.h!)") if cnt != cap else None'
	@if grep -rnE 'CommonDigest|CC_SHA256|1099511628211|100000001[bB]3|14695981039346656037|[cC][bB][fF]29[cC][eE]484222325|16777619|2166136261|0x[eE][dD][bB]88320' \
	        bellows/ nibbler/ smelter/ tongs/ anvil/ casts/ core/include/ core/src/ core/polish/ forge/ shopkeep/ --exclude-dir=tests \
	        | grep -vE '^bellows/(contract|src)/bs_bellows_hash\.(h|c):'; then \
		echo "[FAIL] Gate A11g: duplicate FNV/CRC32/SHA-256 hash primitive detected outside bs_hash (use bellows/contract/bs_bellows_hash.h)!"; exit 1; \
	fi
	@echo "[PASS] Gate A11: 0 polling/sleep/spin loops, 0 core/forge/smelter pthread_cond/pthread_mutex/std::mutex, 0 blocking waitUntilCompleted, 0 duplicate hash primitives"
	@if [ -z "$(SPIRV_VAL)" ] || [ ! -x "$(SPIRV_VAL)" ]; then \
		echo "[FAIL] Gate A12: spirv-val binary not found!"; exit 1; \
	fi; \
	spv_cnt=0; \
	for f in $$(find core forge wine -name '*.spv' | sort); do \
		"$(SPIRV_VAL)" --target-env vulkan1.3 "$$f" || { echo "[FAIL] Gate A12: spirv-val failed on $$f!"; exit 1; }; \
		spv_cnt=$$((spv_cnt + 1)); \
	done; \
	if [ "$$spv_cnt" -eq 0 ]; then \
		echo "[FAIL] Gate A12: 0 .spv fixtures found (vacuous pass forbidden)!"; exit 1; \
	fi; \
	echo "[PASS] Gate A12: $$spv_cnt/$$spv_cnt SPIR-V fixtures passed spirv-val --target-env vulkan1.3"
	@for f in $$(find wine/vk_pe wine/vk_icd -type f -name '*.c' -not -path '*/tests/*'); do \
		lines=$$(wc -l < "$$f" | tr -d ' '); \
		if [ "$$lines" -gt 1800 ]; then \
			echo "[FAIL] Gate A13a: $$f has $$lines lines (ceiling: 1800)!"; exit 1; \
		fi; \
	done
	@if find wine/vk_pe wine/vk_icd -type f -name '*.inc' | grep -q .; then \
		echo "[FAIL] Gate A13b: unity-include .inc file detected in wine/vk_pe/ or wine/vk_icd/!"; exit 1; \
	fi
	@if grep -nE '(^|\s)struct\s+vk_[A-Za-z0-9_]+_(obj|state)\s*\{|\bbs_vk_(mutex|cond|rmutex)_t\b|_(lock|unlock|broadcast|timedwait_ms)\s*\(' wine/vk_pe/bs_vk_fe_*.h; then \
		echo "[FAIL] Gate A13c: internal object/state struct, sync primitive, or remote lock wrapper leaked in frontend headers!"; exit 1; \
	fi
	@python3 -c 'import glob, subprocess, collections, sys; \
sys.setrecursionlimit(2000); \
exec("def chk(pat, nm_bin, label):\n objs=sorted(glob.glob(pat))\n assert len(objs)>=8, f\"Expected >=8 {pat}, found {len(objs)}\"\n defs,uses={},collections.defaultdict(set)\n for o in objs:\n  n=o.split(\"/\")[-1]\n  for line in subprocess.check_output([nm_bin,\"-g\",o],text=True).splitlines():\n   p=line.split()\n   if len(p)==2 and p[0]==\"U\": uses[n].add(p[1])\n   elif len(p)>=3 and p[1] in (\"T\",\"S\",\"D\",\"B\"): defs[p[2]]=n\n edges={o.split(\"/\")[-1]:{defs[s] for s in uses[o.split(\"/\")[-1]] if s in defs and defs[s]!=o.split(\"/\")[-1]} for o in objs}\n idx,low,st,on,cnt,sccs={},{},[],set(),[0],[]\n def sc(v):\n  idx[v]=low[v]=cnt[0]; cnt[0]+=1; st.append(v); on.add(v)\n  for w in edges[v]:\n   if w not in idx: sc(w); low[v]=min(low[v],low[w])\n   elif w in on: low[v]=min(low[v],idx[w])\n  if low[v]==idx[v]:\n   c=[]\n   while True:\n    w=st.pop(); on.remove(w); c.append(w)\n    if w==v: break\n   if len(c)>1: sccs.append(c)\n for n in edges:\n  if n not in idx: sc(n)\n if sccs: sys.exit(f\"[FAIL] Gate A13d ({label}): call cycles detected: {sccs}\")\nchk(\"build/obj/icd_*.o\",\"nm\",\"Darwin ICD\")\nif \"$(MINGW64_NM)\": chk(\"build/obj/pe_*.o\",\"$(MINGW64_NM)\",\"Win32 x86_64 PE\")\nif \"$(MINGW_ARM64EC_NM)\": chk(\"build/obj/ec_*.o\",\"$(MINGW_ARM64EC_NM)\",\"Win32 ARM64EC PE\")\nif \"$(MINGW32_NM)\": chk(\"build/obj/pe32_*.o\",\"$(MINGW32_NM)\",\"Win32 i386 PE\")")'
	@python3 -c 'import glob, re, sys; \
exec("def strip_c(s):\n o,i,n=[],0,len(s)\n while i<n:\n  c=s[i]\n  if c==\"/\" and i+1<n and s[i+1]==\"/\":\n   while i<n and s[i]!=\"\\n\": i+=1\n  elif c==\"/\" and i+1<n and s[i+1]==\"*\":\n   i+=2\n   while i+1<n and not (s[i]==\"*\" and s[i+1]==\"/\"): o.append(\"\\n\" if s[i]==\"\\n\" else \" \"); i+=1\n   i+=2\n  elif c in (\"\\\"\",\"\\x27\"):\n   q=c; o.append(\" \"); i+=1\n   while i<n and s[i]!=q:\n    if s[i]==\"\\\\\" and i+1<n: o.append(\"\\n\" if s[i+1]==\"\\n\" else \" \"); i+=2\n    else: o.append(\"\\n\" if s[i]==\"\\n\" else \" \"); i+=1\n   if i<n: i+=1\n  else: o.append(c); i+=1\n return \"\".join(o)\nfiles=sorted(f for p in (\"wine/vk_pe/*.c\",\"wine/vk_icd/*.c\") for f in glob.glob(p))\nassert len(files)>=15, f\"Expected >=15 frontend C files, found {len(files)}\"\nbad=[]\nfor f in files:\n s=re.sub(r\"(?m)^[ \\t]*#(?:\\\\\\n|[^\\n])*\",lambda m:\"\\n\"*m.group(0).count(\"\\n\"),strip_c(open(f).read()))\n d,lt,fs,fn=0,0,None,None\n for i,ch in enumerate(s):\n  if ch==\"{\":\n   if d==0:\n    h=s[lt:i].rstrip()\n    if h.endswith(\")\"):\n     pd,pi=0,len(h)-1\n     while pi>=0:\n      if h[pi]==\")\": pd+=1\n      elif h[pi]==\"(\":\n       pd-=1\n       if pd==0: break\n      pi-=1\n     pre=h[:pi].rstrip(); m=re.search(r\"([A-Za-z_][A-Za-z0-9_]*)\\s*$$\",pre)\n     if m and \"=\" not in pre:\n      so=lt\n      while so<i and s[so] in \" \\t\\r\\n\": so+=1\n      fs,fn=s.count(\"\\n\",0,so)+1,m.group(1)\n   d+=1\n  elif ch==\"}\":\n   d-=1\n   if d==0:\n    if fs is not None:\n     ln=s.count(\"\\n\",0,i)+1-fs+1\n     if ln>100: bad.append((ln,f,fs,fn))\n     fs=fn=None\n    lt=i+1\n  elif ch==\";\" and d==0: lt=i+1\nif bad:\n bad.sort(reverse=True)\n msg=\"\\n\".join(f\"  {ln}L {f}:{fs} {fn}()\" for ln,f,fs,fn in bad)\n sys.exit(f\"[FAIL] Gate A13e: {len(bad)} function(s) exceed 100L ceiling:\\n{msg}\")")'
	@if grep -rn 'bs_vk_fe_tmp_cmdbuf_' wine/vk_pe/ wine/vk_icd/ --exclude-dir=tests; then \
		echo "[FAIL] Gate A13f: ad-hoc bs_vk_fe_tmp_cmdbuf_* detected in wine/vk_pe/ or wine/vk_icd/!"; exit 1; \
	fi
	@if grep -rnE 'cpu_buf\s*=\s*.*(calloc|malloc)\(' wine/vk_pe/ wine/vk_icd/ --exclude-dir=tests; then \
		echo "[FAIL] Gate A13f: non-bs_mem cpu_buf heap fallback detected in wine/vk_pe/ or wine/vk_icd/!"; exit 1; \
	fi
	@if grep -nE '\b(vkAllocateMemory|vkCreateBuffer)\(' wine/vk_pe/bs_vk_fe_v14.c; then \
		echo "[FAIL] Gate A13f: internal vkAllocateMemory/vkCreateBuffer bypass detected in wine/vk_pe/bs_vk_fe_v14.c!"; exit 1; \
	fi
	@echo "[PASS] Gate A13: wine/vk_pe + wine/vk_icd clean (all .c <=1800L, 0 .inc, sealed narrow bs_vk_fe_*.h + 0 remote locks, 0 call cycles Darwin+Win32, all fns <=100L, 0 tmp_cmdbuf/cpu_buf/v14 alloc bypasses)"
	@python3 -c 'import glob, os, re, sys; \
exec("""local_ws = os.path.isdir("../SessionTemplateFolder") and not os.path.islink("../SessionTemplateFolder")\nall_cands = ("../API_INDEX.md", "../APIIndex.md", "API_INDEX.md", "APIIndex.md")\nbad_links = [p for p in all_cands if os.path.islink(p)]\nif bad_links: sys.exit(f"[FAIL] Gate A14: symlinked router forbidden: {bad_links[0]}")\ncands = ("../API_INDEX.md", "../APIIndex.md") if local_ws else all_cands\nidx = next((p for p in cands if os.path.isfile(p)), None)\non_disk = sorted(glob.glob("api_index/*.md"))\nerrs = []\nif idx:\n router_txt = open(idx).read()\n raw_links = re.findall(r"(?:Blacksmith/)?api_index/[A-Za-z0-9_.-]+\\.md", router_txt)\n linked = sorted(set(re.sub(r"^Blacksmith/", "", p) for p in raw_links))\n if idx.startswith("../"):\n  for bp in sorted(set(p for p in raw_links if not p.startswith("Blacksmith/"))):\n   errs.append(f"{idx}: top-level router link `{bp}` must use `Blacksmith/` prefix")\n for p in linked:\n  if not os.path.isfile(p): errs.append(f"{idx}: broken router link to missing `{p}`")\n for p in on_disk:\n  if p not in linked: errs.append(f"{idx}: orphan box index `{p}` not linked in router")\n files = [idx] + [p for p in linked if os.path.isfile(p)]\nelif local_ws:\n sys.exit("[FAIL] Gate A14: top-level ../API_INDEX.md missing!")\nelse:\n if not on_disk: sys.exit("[FAIL] Gate A14: api_index/*.md missing!")\n linked = on_disk\n files = list(on_disk)\nrows = checked = 0; cache = {}; indexed_hdrs = set()\nfor f in files:\n for ln_no, line in enumerate(open(f), 1):\n  if not line.startswith("|"): continue\n  cols = [c.strip() for c in line.strip().strip("|").split("|")]\n  if len(cols) != 4: continue\n  hm = re.search(r"`([A-Za-z0-9_./-]+\\.h(?:pp)?)`", cols[1])\n  if not hm: continue\n  hdr = hm.group(1); rows += 1; indexed_hdrs.add(hdr)\n  if not os.path.isfile(hdr): errs.append(f"{f}:L{ln_no}: header not found: {hdr}"); continue\n  if hdr not in cache: cache[hdr] = open(hdr).read()\n  syms = re.findall(r"`([A-Za-z_][A-Za-z0-9_]*)`", cols[0])\n  if not syms: errs.append(f"{f}:L{ln_no}: no symbols listed for {hdr}"); continue\n  if len(syms) > 12: errs.append(f"{f}:L{ln_no}: {len(syms)} symbols exceeds 12-symbol row cap")\n  if len(cols[2]) > 200: errs.append(f"{f}:L{ln_no}: Contract col {len(cols[2])} chars > 200")\n  if len(cols[3]) > 160: errs.append(f"{f}:L{ln_no}: Use-instead-of col {len(cols[3])} chars > 160")\n  for sym in syms:\n   checked += 1\n   if not re.search(rf"\\b{re.escape(sym)}\\b", cache[hdr]):\n    errs.append(f"{f}:L{ln_no}: symbol `{sym}` not declared in `{hdr}`")\npub_hdrs = sorted(set(glob.glob("abi/*.h") + glob.glob("*/contract/*.h") + glob.glob("window/include/*.h") + glob.glob("shopkeep/*/include/*.h")))\nfor ph in pub_hdrs:\n if ph not in indexed_hdrs: errs.append(f"unindexed public contract header `{ph}` (add to owning api_index/<box>.md)")\nif checked == 0: sys.exit("[FAIL] Gate A14: API_INDEX.md / api_index/*.md has 0 verified entries!")\nif errs: sys.exit("[FAIL] Gate A14: API_INDEX drift detected:\\n  " + "\\n  ".join(errs))\nlabel = f"{idx} router" if idx else "standalone api_index/*.md"\nprint(f"[PASS] Gate A14: {label} + {len(linked)} box index(es) verified ({rows} rows, {checked}/{checked} symbols live, {len(pub_hdrs)}/{len(pub_hdrs)} public contract headers indexed)")""")'
	@python3 -c 'import glob, re, sys; \
exec("""def strip_c(s):\n o, i, n = [], 0, len(s)\n while i < n:\n  c = s[i]\n  if c == "/" and i + 1 < n and s[i + 1] == "/":\n   while i < n and s[i] != "\\n": i += 1\n  elif c == "/" and i + 1 < n and s[i + 1] == "*":\n   i += 2\n   while i + 1 < n and not (s[i] == "*" and s[i + 1] == "/"): o.append("\\n" if s[i] == "\\n" else " "); i += 1\n   i += 2\n  else: o.append(c); i += 1\n return "".join(o)\nh = [f for f in sorted(glob.glob("wine/vk_pe/*.c")) if re.search(r"bs_vk_client_alloc_staging\\([^;]*,\\s*8ull\\b", strip_c(open(f).read()))]\nif h: sys.exit(f"[FAIL] Gate A15a: hardcoded 8ull staging retire epoch in {h}")\nh = [f for f in ["wine/vk_pe/bs_vk_fe_sync.c"] if re.search(r"bs_vk_client_wait_frame\\([^;]*,\\s*30000u?\\b", strip_c(open(f).read()))]\nif h: sys.exit(f"[FAIL] Gate A15b: hardcoded 30000u wait timeout in {h}")\nh = [f for p in ("smelter/src/*.cpp","smelter/src/*.hpp") for f in sorted(glob.glob(p)) if re.search(r"OP_DEMOTE[^0-9]*238\\b|\\b238u?\\b[^\\n]*Demote", open(f).read())]\nif h: sys.exit(f"[FAIL] Gate A15d: stale OpDemote=238 opcode in {h}")\nh = [f for p in ("forge/**/*.c","forge/**/*.cpp","shopkeep/**/*.c","shopkeep/**/*.cpp") for f in sorted(glob.glob(p, recursive=True)) if "/tests/" not in f and re.search(r"\\bgetenv\\s*\\(", strip_c(open(f).read()))]\nif h: sys.exit(f"[FAIL] Gate A15e: stray raw getenv() in forge/shopkeep (use bellows bs_os_getenv): {h}")\nh = [f for p in ("wine/xess_pe/*","wine/fsr_pe/*","wine/dlss_pe/*","wine/*/bs_pe_interop_bind.*") for f in sorted(glob.glob(p))]\nif h: sys.exit(f"[FAIL] Gate A15f: retired vendor upscaler PE/interop files still in Blacksmith (owned by out-of-tree Patrons): {h}")\nprint("[PASS] Gate A15: Wave A-F regression locks clean (0 8ull staging, 0 30000u waits, 0 OpDemote=238, 0 forge/shopkeep raw getenv, 0 legacy vendor upscaler PEs)")""")'
	@if grep -nE '\bswitch\s*\(' wine/drv/src/bs_drv_input.c; then \
		echo "[FAIL] Gate A15g: switch statement regressed in wine/drv/src/bs_drv_input.c (keep k_drv_cmd_ops[] table)!"; exit 1; \
	fi
	@if ! grep -q 'MOUSEEVENTF_MOVE_NOCOALESCE' wine/drv/src/bs_drv_input.c || ! grep -q 'SEND_HWMSG_RAWINPUT' wine/drv/src/bs_drv_input.c; then \
		echo "[FAIL] Gate A15g: bs_drv_input.c missing MOUSEEVENTF_MOVE_NOCOALESCE or SEND_HWMSG_RAWINPUT!"; exit 1; \
	fi
	@if [ $$(wc -l < window/src/bs_window.swift) -gt 1800 ]; then \
		echo "[FAIL] Gate A15g: window/src/bs_window.swift exceeds 1800-line ceiling!"; exit 1; \
	fi
	@echo "[PASS] Gate A15g: Raw mouse + input driver locks clean (0 switch in bs_drv_input.c, SEND_HWMSG_RAWINPUT + NOCOALESCE active, bs_window.swift <=1800L)"
	@if nm $(VK_ICD_DYLIB) $(WINE_SO) 2>/dev/null | grep -iE 'spvc_|spirv_cross' || otool -L $(VK_ICD_DYLIB) $(WINE_SO) 2>/dev/null | grep -i 'spirv-cross'; then \
		echo "[FAIL] Gate A16a: SPIRV-Cross symbol or dylib linked into $(VK_ICD_DYLIB) or $(WINE_SO)!"; exit 1; \
	fi
	@for sym in _bs_smelter_ctx_create _bs_smelter_mod_emit_metallib _bs_smelter_get_util_air; do \
		if ! nm -g $(LIB_SMELTER) 2>/dev/null | grep -q " T $$sym$$"; then \
			echo "[FAIL] Gate A16b: missing Smelter AIR symbol $$sym in $(LIB_SMELTER)!"; exit 1; \
		fi; \
	done
	@metal_bin=$$(xcrun -sdk macosx --find metal 2>/dev/null); \
	air_val=$$(dirname "$$metal_bin")/air-validate; \
	if [ -z "$$metal_bin" ] || [ ! -x "$$air_val" ]; then \
		echo "[FAIL] Gate A16c: Metal toolchain air-validate not found (vacuous pass forbidden)!"; exit 1; \
	fi
	@echo "[PASS] Gate A16: Smelter AIR binary lock verified (0 SPIRV-Cross in ICD/ingress, 3/3 bs_smelter_* exported, air-validate live)"
	@python3 -c 'import glob, re, sys; \
exec("""def strip_c(s):\n o, i, n = [], 0, len(s)\n while i < n:\n  c = s[i]\n  if c == "/" and i + 1 < n and s[i + 1] == "/":\n   while i < n and s[i] != "\\n": i += 1\n  elif c == "/" and i + 1 < n and s[i + 1] == "*":\n   i += 2\n   while i + 1 < n and not (s[i] == "*" and s[i + 1] == "/"): o.append("\\n" if s[i] == "\\n" else " "); i += 1\n   i += 2\n  else: o.append(c); i += 1\n return "".join(o)\nsm_srcs = sorted(glob.glob("smelter/src/*.cpp") + glob.glob("smelter/src/*.hpp") + glob.glob("smelter/contract/*.hpp"))\nh = [f for f in sm_srcs if not f.endswith("bs_smelter_ops.cpp") and re.search(r"value_type\\([^)]*\\)\\s*!=\\s*mod\\.ty_i(?:32|16)\\(\\)[^\\n;]*Op::Trunc", strip_c(open(f).read()))]\nif h: sys.exit(f"[FAIL] Gate A17a: unguarded != ty_i32/i16 Op::Trunc cast outside bs_smelter_ops.cpp: {h}")\nh = [f for f in sm_srcs if re.search(r"\\bHostResTable\\b", strip_c(open(f).read()))]\nif h: sys.exit(f"[FAIL] Gate A17b: legacy HostResTable detected in {h}")\nh = [f for f in sm_srcs if re.search(r"\\b(fopen|ofstream|ifstream|getenv)\\b|FILE\\s*\\*", strip_c(open(f).read()))]\nif h: sys.exit(f"[FAIL] Gate A17c: file I/O or getenv detected in pure-buffer smelter/: {h}")\nprint("[PASS] Gate A17: Smelter systemic hardening locks clean (0 unguarded Trunc casts, 0 HostResTable, 0 engine file I/O)")""")'
	@python3 scripts/audit_vk_spec.py --self-test
	@python3 scripts/audit_vk_spec.py
	@python3 scripts/audit_smelter_hygiene.py --self-test
	@python3 scripts/audit_smelter_hygiene.py
	@python3 scripts/audit_test_hygiene.py --self-test
	@python3 scripts/audit_test_hygiene.py
	@MINGW64_NM="$(MINGW64_NM)" MINGW32_NM="$(MINGW32_NM)" MINGW_ARM64EC_NM="$(MINGW_ARM64EC_NM)" MINGW_ARM64EC_OBJDUMP="$(MINGW_ARM64EC_OBJDUMP)" ./core/tests/test_bs_mem_exclusivity.sh
	@for bin in "$(RUNTIME_DIR)/bin/bs_shopkeep_runner" \
	            "$(RUNTIME_DIR)/bin/blacksmith.bsmith" \
	            "$(RUNTIME_DIR)/bin/bs_forge_ingress.so" \
	            "$(RUNTIME_DIR)/bin/blacksmith_vk_icd.bsmith" \
	            "$(RUNTIME_DIR)/bin/blacksmith_vk_khronos.bsmith" \
	            "$(RUNTIME_DIR)/bin/bs_display_seed" \
	            "$(RUNTIME_DIR)/bin/drv/aarch64-unix/wineblacksmith.so" \
	            "$(RUNTIME_DIR)/Casts/vol.bsmith"; do \
		if [ ! -f "$$bin" ]; then echo "[FAIL] Gate A22a: missing runtime payload $$bin"; exit 1; fi; \
		bad=$$(otool -L "$$bin" | tail -n +2 | grep -vE '^[[:space:]]*(/System/|/usr/lib/|@rpath/|@loader_path/)' || true); \
		if [ -n "$$bad" ]; then echo "[FAIL] Gate A22a: non-system dylib in $$bin: $$bad"; exit 1; fi; \
	done
	@for bsm in "$(RUNTIME_DIR)/bin/blacksmith.bsmith" \
	            "$(RUNTIME_DIR)/bin/blacksmith_vk_icd.bsmith" \
	            "$(RUNTIME_DIR)/bin/blacksmith_vk_khronos.bsmith" \
	            "$(RUNTIME_DIR)/Casts/vol.bsmith" \
	            "$(SDK_PAYLOAD_DIR)/lib/blacksmith.bsmith" \
	            "$(SDK_PAYLOAD_DIR)/lib/blacksmith_vk_khronos.bsmith"; do \
		if ! otool -hv "$$bsm" | grep -q 'DYLIB'; then \
			echo "[FAIL] Gate A22b: $$bsm must be Mach-O MH_DYLIB"; exit 1; \
		fi; \
		codesign --verify --strict "$$bsm" || { echo "[FAIL] Gate A22b: codesign --verify --strict failed on $$bsm!"; exit 1; }; \
	done
	@if ! grep -q '"./blacksmith_vk_icd.bsmith"' "$(RUNTIME_DIR)/bin/blacksmith_icd.json"; then \
		echo "[FAIL] Gate A22a: blacksmith_icd.json must point to ./blacksmith_vk_icd.bsmith"; exit 1; \
	fi
	@for shf in "$(RUNTIME_DIR)/Shelves/shelf_wine1123/shelf.conf" \
	            "$(RUNTIME_DIR)/Shelves/shelf_vkd3d/shelf.conf" \
	            "$(RUNTIME_DIR)/patrons.conf" \
	            "$(RUNTIME_DIR)/steam-tool/run" \
	            "$(RUNTIME_DIR)/steam-tool/toolmanifest.vdf"; do \
		if [ ! -f "$$shf" ]; then echo "[FAIL] Gate A22a: missing staged runtime manifest/shim $$shf"; exit 1; fi; \
	done
	@for pe in "$(RUNTIME_DIR)/bin/arm64ec/bs_forge_ingress.dll" \
	           "$(RUNTIME_DIR)/bin/arm64ec/vulkan-1.dll" \
	           "$(RUNTIME_DIR)/bin/i386/bs_forge_ingress.dll" \
	           "$(RUNTIME_DIR)/bin/i386/vulkan-1.dll"; do \
		if [ ! -f "$$pe" ]; then echo "[FAIL] Gate A22a: missing staged PE payload $$pe"; exit 1; fi; \
	done
	@for c in $(CAST_DYLIBS); do \
		staged="$(RUNTIME_DIR)/Casts/$$(basename "$$c")"; \
		cexp=$$(nm -gU "$$staged" | awk '{print $$3}' | sort); \
		if [ "$$cexp" != "_bs_forge_plugin_get_abi_v1" ]; then \
			echo "[FAIL] Gate A22a: staged $$staged exported symbol mismatch:"; echo "$$cexp"; exit 1; \
		fi; \
	done
	@if grep -rn '/Users/' "$(RUNTIME_DIR)/steam-tool/"; then \
		echo "[FAIL] Gate A22c: hardcoded /Users/ path leaked inside $(RUNTIME_DIR)/steam-tool/!"; exit 1; \
	fi
	@echo "[PASS] Gate A22: Pre-compiled .bsmith runtime distribution clean (4/4 runtime + 2/2 SDK .bsmith MH_DYLIB signed & verified, blacksmith_icd.json OK, 1/1 Cast exports strictly _bs_forge_plugin_get_abi_v1, 0 non-system dylibs, 0 /Users/ leaks)"
	@python3 scripts/audit_repo_hygiene.py --self-test
	@python3 scripts/audit_repo_hygiene.py
	@python3 scripts/audit_forge_payload.py --self-test
	@python3 scripts/audit_forge_payload.py
	@python3 scripts/audit_silent_failures.py --self-test
	@python3 scripts/audit_silent_failures.py
	@python3 scripts/audit_nibbler_isolation.py --self-test
	@python3 scripts/audit_nibbler_isolation.py
	@python3 scripts/audit_c4_fences.py --self-test
	@MINGW64_NM="$(MINGW64_NM)" MINGW32_NM="$(MINGW32_NM)" MINGW_ARM64EC_NM="$(MINGW_ARM64EC_NM)" python3 scripts/audit_c4_fences.py
	@python3 scripts/audit_masterlist.py --self-test
	@python3 scripts/audit_masterlist.py --check-source blacksmith-source.json --version-header abi/bs_abi_version.h
	@echo "=== BLACKSMITH ARCHITECTURAL AUDIT: ALL 28 GATES PASSED ==="

test-mem-exclusivity:
	@MINGW64_NM="$(MINGW64_NM)" MINGW32_NM="$(MINGW32_NM)" MINGW_ARM64EC_NM="$(MINGW_ARM64EC_NM)" MINGW_ARM64EC_OBJDUMP="$(MINGW_ARM64EC_OBJDUMP)" ./core/tests/test_bs_mem_exclusivity.sh

test-wine: audit install-wine | $(TBIN)
	@if [ -z "$(BLACKSMITH_PATRONS_DIR)" ] || [ ! -d "$(BLACKSMITH_PATRONS_DIR)/vk.patron" ]; then \
		echo "[FAIL] test-wine requires BLACKSMITH_PATRONS_DIR=/path/to/patrons (containing vk.patron, display.patron, gdi.patron, xess.patron, fsr.patron, dlss.patron, etc.)"; exit 1; \
	fi
	@echo "=== [WINE E2E 1/14] test_bs_wine_parallel_vk.exe (4 threads -> 1 Metal 4 commit, MTL_DEBUG_LAYER=1) ==="
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) $(VK_INC) wine/tests/test_bs_wine_parallel_vk.c $(LIB_MEM_HOST_PE) -o $(TBIN)/test_bs_wine_parallel_vk.exe
	@rm -rf $(CURDIR)/$(BUILD)/test_wine_pfx /tmp/bs_make_par.log
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 MTLF_VK_TRACE=/tmp/bs_make_par.log ./scripts/run_c2.sh --headless --prefix $(CURDIR)/$(BUILD)/test_wine_pfx $(TBIN)/test_bs_wine_parallel_vk.exe 2>&1 | grep -v "wineusb:"'
	@grep -q "parallel_commit count=4" /tmp/bs_make_par.log && echo "[PASS] VERIFIED parallel_commit count=4 in Wine PE trace"
	@echo "=== [WINE E2E 2/14] benchmarks/scenes_vk/vk_compile_scene.exe (MTL_DEBUG_LAYER=1) ==="
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 ./scripts/run_c2.sh --headless --prefix $(CURDIR)/$(BUILD)/test_wine_pfx benchmarks/scenes_vk/vk_compile_scene.exe --headless 2>&1 | grep -v "wineusb:"'
	@echo "=== [WINE E2E 3/14] test_bs_wine_steamclient_redirect.exe (64-bit steamclient64.dll -> lsteamclient.dll) ==="
	@mkdir -p $(TBIN)/steamclient64_test
	$(MINGW64) $(CFLAGS_PE) -shared -DBUILD_MOCK_STEAMCLIENT wine/tests/test_bs_wine_steamclient_redirect.c -o $(TBIN)/steamclient64_test/steamclient64.dll
	$(MINGW64) $(CFLAGS_PE) -shared -DBUILD_MOCK_LSTEAMCLIENT wine/tests/test_bs_wine_steamclient_redirect.c -o $(TBIN)/steamclient64_test/lsteamclient.dll
	$(MINGW64) $(CFLAGS_PE) wine/tests/test_bs_wine_steamclient_redirect.c -o $(TBIN)/steamclient64_test/test_bs_wine_steamclient_redirect.exe
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx WINEDEBUG=-all ../BlacksmithWINE.app/Contents/MacOS/BlacksmithWINE $(TBIN)/steamclient64_test/test_bs_wine_steamclient_redirect.exe
	@echo "=== [WINE E2E 4/14] test_bs_wine_steamclient_redirect_x86.exe (32-bit steamclient.dll -> lsteamclient.dll) ==="
	@mkdir -p $(TBIN)/steamclient32_test
	$(MINGW32) $(CFLAGS_PE) -shared -DBUILD_MOCK_STEAMCLIENT wine/tests/test_bs_wine_steamclient_redirect.c -o $(TBIN)/steamclient32_test/steamclient.dll
	$(MINGW32) $(CFLAGS_PE) -shared -DBUILD_MOCK_LSTEAMCLIENT wine/tests/test_bs_wine_steamclient_redirect.c -o $(TBIN)/steamclient32_test/lsteamclient.dll
	$(MINGW32) $(CFLAGS_PE) wine/tests/test_bs_wine_steamclient_redirect.c -o $(TBIN)/steamclient32_test/test_bs_wine_steamclient_redirect_x86.exe
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx WINEDEBUG=-all ../BlacksmithWINE.app/Contents/MacOS/BlacksmithWINE $(TBIN)/steamclient32_test/test_bs_wine_steamclient_redirect_x86.exe
	@echo "=== [WINE E2E 5/14] test_bs_wine_no_spurious_drain.exe (2500 DS updates + 10 query waits -> 0 runtime drains, MTL_DEBUG_LAYER=1) ==="
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) $(VK_INC) wine/tests/test_bs_wine_no_spurious_drain.c $(LIB_MEM_HOST_PE) -o $(TBIN)/test_bs_wine_no_spurious_drain.exe
	@rm -f /tmp/bs_make_drain_stats.txt
	@BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 MTLF_VK_STATS=1 MTLF_VK_STATS_WARMUP=1 MTLF_VK_STATS_PATH=Z:/tmp/bs_make_drain_stats.txt ./scripts/run_c2.sh --headless --prefix $(CURDIR)/$(BUILD)/test_wine_pfx $(TBIN)/test_bs_wine_no_spurious_drain.exe Z:/tmp/bs_make_drain_stats.txt
	@echo "=== [WINE E2E 6/14] test_bs_wine_mesh_shader.exe (VK_EXT_mesh_shader Task+Mesh+Indirect+IndirectCount, MTL_DEBUG_LAYER=1) ==="
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) $(VK_INC) wine/tests/test_bs_wine_mesh_shader.c $(LIB_MEM_HOST_PE) -o $(TBIN)/test_bs_wine_mesh_shader.exe
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 ./scripts/run_c2.sh --headless --prefix $(CURDIR)/$(BUILD)/test_wine_pfx $(TBIN)/test_bs_wine_mesh_shader.exe 2>&1 | grep -v "wineusb:"'
	@echo "=== [WINE E2E 7/14] test_bs_wine_gdi_window.exe (Win32 GDI + Cursor + ClipCursor -> wineblacksmith.so -> Forge gdi.v1 Metal 4, MTL_DEBUG_LAYER=1) ==="
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) wine/tests/test_bs_wine_gdi_window.c $(LIB_MEM_HOST_PE) -lgdi32 -luser32 -o $(TBIN)/test_bs_wine_gdi_window.exe
	@rm -f /tmp/bs_make_gdi_trace.log /tmp/bs_make_winedrv.log
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=d" ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wine reg add 'HKCU\Software\Wine\Drivers' /v Graphics /t REG_SZ /d blacksmith /f >/dev/null 2>&1
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wineserver -w
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wineserver -k 2>/dev/null || true
	@cp -f wine/drv/aarch64-windows/wineblacksmith.drv "$(CURDIR)/$(BUILD)/test_wine_pfx/drive_c/windows/system32/wineblacksmith.drv"
	@BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx WINEDEBUG=-all WINEDLLOVERRIDES="winemac.drv=d;mscoree,mshtml=d" WINEDLLPATH="$(CURDIR)/$(BUILD):$(CURDIR)/wine/drv" P_GDI_HEADLESS=1 P_GDI_TRACE=/tmp/bs_make_gdi_trace.log BS_WINEDRV_LOG=1 ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wine $(TBIN)/test_bs_wine_gdi_window.exe 2>/tmp/bs_make_winedrv.log
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wineserver -k 2>/dev/null || true
	@grep -q "CREATE id=" /tmp/bs_make_gdi_trace.log && grep -q "FLUSH id=" /tmp/bs_make_gdi_trace.log && grep -q "TITLE id=" /tmp/bs_make_gdi_trace.log && grep -q "FRAME id=" /tmp/bs_make_gdi_trace.log && grep -q "DESTROY id=" /tmp/bs_make_gdi_trace.log && grep -q "SetCursor hcur=.* 4x4 hot=(1,2) pub=1" /tmp/bs_make_winedrv.log && grep -q "SetCursor hcur=.* 4x4 hot=(1,1) pub=1" /tmp/bs_make_winedrv.log && grep -q "SetCursor -> HIDDEN" /tmp/bs_make_winedrv.log && grep -q "GetCursorInfo -> HIDDEN" /tmp/bs_make_winedrv.log && grep -q "ClipCursor .* -> mode=2" /tmp/bs_make_winedrv.log && grep -q "ClipCursor .* -> mode=1" /tmp/bs_make_winedrv.log && grep -q "ClipCursor .* -> mode=0" /tmp/bs_make_winedrv.log && echo "[PASS] VERIFIED Win32 GDI + Cursor + ClipCursor -> wineblacksmith.so -> Forge gdi.v1 (CREATE+FLUSH+TITLE+FRAME+DESTROY+CURSOR+CLIP 2/1/0)"
	@echo "=== [WINE E2E 8/14] test_bs_wine_surface_extent.exe (VK_KHR_win32_surface HWND client-rect extent, MTL_DEBUG_LAYER=1) ==="
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) $(VK_INC) wine/tests/test_bs_wine_surface_extent.c $(LIB_MEM_HOST_PE) -luser32 -o $(TBIN)/test_bs_wine_surface_extent.exe
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 ./scripts/run_c2.sh --headless --prefix $(CURDIR)/$(BUILD)/test_wine_pfx $(TBIN)/test_bs_wine_surface_extent.exe 2>&1 | grep -v "wineusb:"'
	@echo "=== [WINE E2E 9/14] test_msync_win32.exe (Win32 darwin_msync 16-thread storm + WaitAny/WaitAll/APC/Abandon) ==="
	$(MINGW64) $(CFLAGS_PE) wine/tests/test_msync_win32.c -o $(TBIN)/test_msync_win32.exe
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx WINEMSYNC=1 WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=d" ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wine $(TBIN)/test_msync_win32.exe
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wineserver -k 2>/dev/null || true
	@echo "=== [WINE E2E 10/14] test_bs_wine_ray_tracing.exe (VK_KHR_acceleration_structure + VK_KHR_ray_query + VK_EXT_sample_locations, MTL_DEBUG_LAYER=1) ==="
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) $(VK_INC) wine/tests/test_bs_wine_ray_tracing.c $(LIB_MEM_HOST_PE) -o $(TBIN)/test_bs_wine_ray_tracing.exe
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 ./scripts/run_c2.sh --headless --prefix $(CURDIR)/$(BUILD)/test_wine_pfx $(TBIN)/test_bs_wine_ray_tracing.exe 2>&1 | grep -v "wineusb:"'
	@echo "=== [WINE E2E 11/14] test_bs_wine_xess.exe (libxess.dll + libxess_fg.dll -> xess.v1 MetalFX, MTL_DEBUG_LAYER=1) ==="
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) $(VK_INC) wine/tests/test_bs_wine_xess.c $(LIB_MEM_HOST_PE) -o $(TBIN)/test_bs_wine_xess.exe
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 ./scripts/run_c2.sh --headless --prefix $(CURDIR)/$(BUILD)/test_wine_pfx $(TBIN)/test_bs_wine_xess.exe 2>&1 | grep -v "wineusb:"'
	@echo "=== [WINE E2E 12/14] test_bs_wine_fsr.exe (amd_fidelityfx_vk.dll -> fsr.v1 MetalFX, MTL_DEBUG_LAYER=1) ==="
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) $(VK_INC) wine/tests/test_bs_wine_fsr.c $(LIB_MEM_HOST_PE) -o $(TBIN)/test_bs_wine_fsr.exe
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 ./scripts/run_c2.sh --headless --prefix $(CURDIR)/$(BUILD)/test_wine_pfx $(TBIN)/test_bs_wine_fsr.exe 2>&1 | grep -v "wineusb:"'
	@echo "=== [WINE E2E 13/14] test_bs_wine_dlss.exe (MTLF_FAKE_NV=1 _nvngx.dll + sl.interposer.dll -> dlss.v1 MetalFX, MTL_DEBUG_LAYER=1) ==="
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) $(VK_INC) wine/tests/test_bs_wine_dlss.c $(LIB_MEM_HOST_PE) -o $(TBIN)/test_bs_wine_dlss.exe
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTLF_FAKE_NV=1 MTL_DEBUG_LAYER=1 ./scripts/run_c2.sh --headless --prefix $(CURDIR)/$(BUILD)/test_wine_pfx $(TBIN)/test_bs_wine_dlss.exe 2>&1 | grep -v "wineusb:"'
	@echo "=== [WINE E2E 14/14] test_bs_wine_raw_mouse.exe (wineblacksmith.so NtUserSendHardwareInput SEND_HWMSG_RAWINPUT -> WM_INPUT 1:1, MTL_DEBUG_LAYER=1) ==="
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) -Ishopkeep/ingress/include wine/tests/test_bs_wine_raw_mouse.c $(LIB_MEM_HOST_PE) -lgdi32 -luser32 -o $(TBIN)/test_bs_wine_raw_mouse.exe
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=d" ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wine reg add 'HKCU\Software\Wine\Drivers' /v Graphics /t REG_SZ /d blacksmith /f >/dev/null 2>&1
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wineserver -w
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wineserver -k 2>/dev/null || true
	@cp -f wine/drv/aarch64-windows/wineblacksmith.drv "$(CURDIR)/$(BUILD)/test_wine_pfx/drive_c/windows/system32/wineblacksmith.drv"
	@cp -f build/arm64ec/bs_forge_ingress.dll "$(CURDIR)/$(BUILD)/test_wine_pfx/drive_c/windows/system32/bs_forge_ingress.dll"
	@BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx WINEDEBUG=-all WINEDLLOVERRIDES="bs_forge_ingress=n;winemac.drv=d;mscoree,mshtml=d" WINEDLLPATH="$(CURDIR)/$(BUILD):$(CURDIR)/wine/drv" P_GDI_HEADLESS=1 BS_WINEDRV_LOG=1 ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wine $(TBIN)/test_bs_wine_raw_mouse.exe 2>/tmp/bs_make_raw_winedrv.log
	@WINEPREFIX=$(CURDIR)/$(BUILD)/test_wine_pfx ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wineserver -k 2>/dev/null || true
	@grep -q "ClipCursor reset=0 clip=0x[1-9a-f].* -> mode=2" /tmp/bs_make_raw_winedrv.log && grep -q "ClipCursor .* clip=0x0 -> mode=0" /tmp/bs_make_raw_winedrv.log && echo "[PASS] VERIFIED Raw-Input full-window ClipCursor auto-lock (mode=2) and release (mode=0)"
	@rm -rf $(CURDIR)/$(BUILD)/test_wine_pfx /tmp/bs_make_par.log /tmp/bs_make_drain_stats.txt /tmp/bs_make_gdi_trace.log /tmp/bs_make_raw_winedrv.log
	@echo "=== [WINE E2E 15/17] test_bs_wine_dxvk_d3d11.exe (64-bit DXVK d3d11.dll + d3d9.dll -> vulkan-1.dll -> patron_vk Metal 4, MTL_DEBUG_LAYER=1) ==="
	@$(MAKE) --no-print-directory test-dxvk-wine BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)"
	@echo "=== [WINE E2E 16/17] test-vkd3d-wine (64-bit VKD3D-Proton d3d12.dll + d3d12core.dll + dxgi.dll -> vulkan-1.dll -> patron_vk Metal 4, MTL_DEBUG_LAYER=1) ==="
	@$(MAKE) --no-print-directory test-vkd3d-wine BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)"
	@echo "=== [WINE E2E 17/17] test-wine-32 (32-bit i386 WoW64 Vulkan 1.4 + 32-bit DXVK D3D11/D3D9 -> Metal 4, MTL_DEBUG_LAYER=1) ==="
	@$(MAKE) --no-print-directory test-wine-32 BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)"
	@echo "=== ALL 17 BLACKSMITH C2 WINE E2E SUITES PASSED ==="

VKD3D_UPSTREAM_VER    := 3.2
VKD3D_UPSTREAM_SHA256 := 48c7bec7ce0846d045d97998a66a9d1a34bc7643ef6dae75a3cb81e810d08d9b
VKD3D_UPSTREAM_URL    := https://github.com/HansKristian-Work/vkd3d-proton/releases/download/v$(VKD3D_UPSTREAM_VER)/vkd3d-proton-$(VKD3D_UPSTREAM_VER).tar.zst

fetch-vkd3d: | $(BUILD)
	@if [ ! -f "$(BUILD)/vkd3d/x64/d3d12.dll" ] || [ ! -f "$(BUILD)/vkd3d/x64/d3d12core.dll" ]; then \
		mkdir -p "$(BUILD)/vkd3d_dl" "$(BUILD)/vkd3d"; \
		curl -fsSL "$(VKD3D_UPSTREAM_URL)" -o "$(BUILD)/vkd3d_dl/vkd3d.tar.zst"; \
		got=$$(shasum -a 256 "$(BUILD)/vkd3d_dl/vkd3d.tar.zst" | awk '{print $$1}'); \
		if [ "$$got" != "$(VKD3D_UPSTREAM_SHA256)" ]; then \
			echo "[FAIL] fetch-vkd3d: SHA-256 mismatch (got $$got, want $(VKD3D_UPSTREAM_SHA256))"; rm -rf "$(BUILD)/vkd3d_dl"; exit 1; \
		fi; \
		zstd -dc "$(BUILD)/vkd3d_dl/vkd3d.tar.zst" | tar -xf - -C "$(BUILD)/vkd3d" --strip-components=1; \
		rm -rf "$(BUILD)/vkd3d_dl"; \
		echo "[OK] Staged official upstream VKD3D-Proton v$(VKD3D_UPSTREAM_VER) -> $(BUILD)/vkd3d/"; \
	fi

test-dxvk-wine: wine install-wine $(LIB_SHOPKEEP_RUNNER) $(LIB_BELLOWS) | $(TBIN)
	@if [ -z "$(BLACKSMITH_PATRONS_DIR)" ] || [ ! -d "$(BLACKSMITH_PATRONS_DIR)/vk.patron" ] || [ ! -d "$(BLACKSMITH_PATRONS_DIR)/dxvk.patron" ]; then \
		echo "[FAIL] test-dxvk-wine requires BLACKSMITH_PATRONS_DIR=/path/to/patrons (containing vk.patron and dxvk.patron)"; exit 1; \
	fi
	$(CC) $(CFLAGS_STRICT) $(INC_SHOPKEEP_RUNNER) shopkeep/runner/tests/test_bs_shopkeep_runner.c $(LIB_SHOPKEEP_RUNNER) $(LIB_BELLOWS) -o $(TBIN)/test_bs_shopkeep_runner
	$(TBIN)/test_bs_shopkeep_runner
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) wine/tests/test_bs_wine_dxvk_d3d11.c $(LIB_MEM_HOST_PE) -ldxguid -luser32 -o $(TBIN)/test_bs_wine_dxvk_d3d11.exe
	@rm -rf $(CURDIR)/$(BUILD)/test_dxvk_pfx
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 DXVK_LOG_PATH=none DXVK_LOG_LEVEL=info ./scripts/run_c2.sh --headless --dxvk --use-build --prefix $(CURDIR)/$(BUILD)/test_dxvk_pfx $(TBIN)/test_bs_wine_dxvk_d3d11.exe 2>&1 | grep -v "wineusb:"'
	@rm -rf $(CURDIR)/$(BUILD)/test_dxvk_pfx

$(TBIN)/test_bs_wine_vkd3d_d3d12.exe: wine/tests/test_bs_wine_vkd3d_d3d12.c $(LIB_MEM_HOST_PE) | $(TBIN)
	$(MINGW64) $(CFLAGS_PE) $(INC_BELLOWS) wine/tests/test_bs_wine_vkd3d_d3d12.c $(LIB_MEM_HOST_PE) -ldxguid -luser32 -o $@

test-vkd3d-wine: wine fetch-vkd3d $(TBIN)/test_bs_wine_vkd3d_d3d12.exe | $(TBIN)
	@if [ -z "$(BLACKSMITH_PATRONS_DIR)" ] || [ ! -d "$(BLACKSMITH_PATRONS_DIR)/vk.patron" ]; then \
		echo "[FAIL] test-vkd3d-wine requires BLACKSMITH_PATRONS_DIR=/path/to/patrons (containing vk.patron; include dxvk.patron for dxgi.dll)"; exit 1; \
	fi
	@rm -rf $(CURDIR)/$(BUILD)/test_vkd3d_pfx
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 VKD3D_DEBUG=warn DXVK_LOG_PATH=none DXVK_LOG_LEVEL=warn ./scripts/run_c2.sh --headless --vkd3d --use-build --prefix $(CURDIR)/$(BUILD)/test_vkd3d_pfx $(TBIN)/test_bs_wine_vkd3d_d3d12.exe 2>&1 | grep -v "wineusb:"'
	@rm -rf $(CURDIR)/$(BUILD)/test_vkd3d_pfx

test-wine-32: wine | $(TBIN)
	@if [ -z "$(BLACKSMITH_PATRONS_DIR)" ] || [ ! -d "$(BLACKSMITH_PATRONS_DIR)/vk.patron" ] || [ ! -d "$(BLACKSMITH_PATRONS_DIR)/dxvk.patron" ]; then \
		echo "[FAIL] test-wine-32 requires BLACKSMITH_PATRONS_DIR=/path/to/patrons (containing vk.patron and dxvk.patron)"; exit 1; \
	fi
	$(MINGW32) $(CFLAGS_PE) $(INC_BELLOWS) $(VK_INC) wine/tests/test_bs_wine_vk32.c $(LIB_MEM_HOST_PE32) -o $(TBIN)/test_bs_wine_vk32.exe
	$(MINGW32) $(CFLAGS_PE) $(INC_BELLOWS) wine/tests/test_bs_wine_dxvk_d3d11.c $(LIB_MEM_HOST_PE32) -ldxguid -luser32 -o $(TBIN)/test_bs_wine_dxvk_d3d11_x86.exe
	@rm -rf $(CURDIR)/$(BUILD)/test_vk32_pfx
	@echo "=== [32-BIT WOW64 E2E 1/2] test_bs_wine_vk32.exe (i386 vulkan-1.dll -> WoW64 UnixLib -> Metal 4, MTL_DEBUG_LAYER=1) ==="
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 ./scripts/run_c2.sh --headless --use-build --prefix $(CURDIR)/$(BUILD)/test_vk32_pfx $(TBIN)/test_bs_wine_vk32.exe 2>&1 | grep -v "wineusb:"'
	@echo "=== [32-BIT WOW64 E2E 2/2] test_bs_wine_dxvk_d3d11_x86.exe (dxvk/x32 d3d11+d3d9 -> i386 vulkan-1.dll -> Metal 4, MTL_DEBUG_LAYER=1) ==="
	@bash -o pipefail -c 'BLACKSMITH_PATRONS_DIR="$(BLACKSMITH_PATRONS_DIR)" MTL_DEBUG_LAYER=1 DXVK_LOG_PATH=none DXVK_LOG_LEVEL=info ./scripts/run_c2.sh --headless --dxvk --use-build --prefix $(CURDIR)/$(BUILD)/test_vk32_pfx $(TBIN)/test_bs_wine_dxvk_d3d11_x86.exe 2>&1 | grep -v "wineusb:"'
	@rm -rf $(CURDIR)/$(BUILD)/test_vk32_pfx

build-lsteamclient: | $(BUILD)
	./scripts/build_lsteamclient.sh

test-lsteamclient-32: build-lsteamclient | $(TBIN)
	$(MINGW32) $(CFLAGS_PE) wine/tests/test_bs_wine_lsteamclient32.c -o $(TBIN)/test_bs_wine_lsteamclient32.exe
	@rm -rf $(CURDIR)/$(BUILD)/test_lsc32_run
	@mkdir -p $(CURDIR)/$(BUILD)/test_lsc32_run/dlls/i386-windows $(CURDIR)/$(BUILD)/test_lsc32_run/dlls/aarch64-unix
	@cp -f "$$HOME/Library/Application Support/notproton/bridge/i386-windows/lsteamclient.dll" $(CURDIR)/$(BUILD)/test_lsc32_run/dlls/i386-windows/lsteamclient.dll
	@cp -f $(CURDIR)/$(BUILD)/lsteamclient/aarch64-unix/lsteamclient.so $(CURDIR)/$(BUILD)/test_lsc32_run/dlls/aarch64-unix/lsteamclient.so
	@echo "=== [32-BIT WOW64 STEAMCLIENT E2E] test_bs_wine_lsteamclient32.exe (i386 lsteamclient.dll -> guest_window lsteamclient.so -> macOS steamclient.dylib) ==="
	@STEAM_COMPAT_CLIENT_INSTALL_PATH="$$HOME/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS" \
		WINEDLLPATH="$(CURDIR)/$(BUILD)/test_lsc32_run/dlls" \
		WINEDLLOVERRIDES="mscoree=d;mshtml=d;lsteamclient=b" \
		WINEPREFIX="$(CURDIR)/$(BUILD)/test_lsc32_run/pfx" \
		WINEDEBUG="err+steamclient" \
		../BlacksmithWINE.app/Contents/MacOS/BlacksmithWINE $(CURDIR)/$(TBIN)/test_bs_wine_lsteamclient32.exe; \
		rc=$$?; \
		WINEPREFIX="$(CURDIR)/$(BUILD)/test_lsc32_run/pfx" ../BlacksmithWINE.app/Contents/SharedSupport/CrossOver/bin/wineserver-arm64 -k 2>/dev/null || true; \
		rm -rf $(CURDIR)/$(BUILD)/test_lsc32_run; \
		exit $$rc

clean:
	rm -rf $(BUILD)

-include $(wildcard $(OBJ)/*.d $(TBIN)/*.d)
