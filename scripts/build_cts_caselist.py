#!/usr/bin/env python3
"""
Blacksmith C4 — Filtered Khronos Vulkan 1.4 CTS Caselist Builder.

Reads upstream Khronos `vk-default.txt` strictly read-only (never modifies
`tools/vk-gl-cts/`) and emits a Blacksmith-scoped caselist (`vk-blacksmith.txt`
plus mirrored per-domain files and a per-rule summary report) that removes:
  1. Rival-vendor proprietary extensions (NVIDIA, AMD, Intel, ARM, Qualcomm,
     Huawei, IMG, Mesa, Valve) EXCEPT upscaler hooks related to DLSS / FSR / XeSS.
  2. Strictly DXVK / vkd3d-proton-only D3D-over-Vulkan translation extensions
     (Blacksmith targets native API Patrons on Forge rather than DXVK).
  3. Non-macOS OS / platform features that Apple/Metal does not expose through
     Vulkan: Vulkan Video (Apple exposes Media Engine via VideoToolbox),
     protected memory / `pipelineProtectedAccess` (Apple restricts DRM to
     AVFoundation; Blacksmith manages memory isolation natively), Linux DRM
     format modifiers & DMA-BUF, Android/XCB/Xlib/Wayland/Linux-DRM WSI,
     Android AHardwareBuffer / external format resolve, Fuchsia Zircon & QNX,
     Linux/POSIX FD & `sync_fd` handles, and Windows NT/KMT kernel handles
     — while explicitly KEEPING `wsi.metal`, `wsi.win32`, `wsi.headless`,
     `wsi.direct` (`VK_KHR_display`), `VK_EXT_external_memory_metal`
     (`mtlbuffer`/`mtltexture`), and `VK_EXT_external_memory_host`.

Every rule is grounded in Khronos CTS `modules/vulkan/**/*.cpp` extension gates
and verified by `--self-test` against both positive matches and negative
supported/core/KHR/macOS non-matches.
"""
from __future__ import annotations

import argparse
from collections import Counter
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass
import os
from pathlib import Path
import re
import sys


@dataclass(frozen=True)
class FilterRule:
    rule_id: str
    category: str   # "vendor", "dxvk", or "platform"
    extension: str
    reason: str
    pattern: re.Pattern[str]


# Explicit upscaler allowlist: never filter DLSS / FSR / XeSS tests if added to CTS.
# All patterns match lowercased case names (`case_name.lower()`) for C-speed ASCII matching.
UPSCALER_ALLOWLIST = re.compile(
    r"nvx_binary_import|nvx_image_view_handle|binary_import|image_view_handle|"
    r"\bdlss\b|\bxess\b|fidelityfx"
)

VENDOR_EXCLUSION_RULES: tuple[FilterRule, ...] = (
    # NVIDIA proprietary domains & extensions (excluding DLSS VK_NVX_*)
    FilterRule(
        "nv_cooperative_vector",
        "vendor",
        "VK_NV_cooperative_vector",
        "NVIDIA proprietary cooperative vector matrix/training domain",
        re.compile(r"^deqp-vk\.cooperative_vector\."),
    ),
    FilterRule(
        "nv_mesh_shader",
        "vendor",
        "VK_NV_mesh_shader",
        "Legacy NVIDIA mesh shader (cross-vendor VK_EXT_mesh_shader is kept)",
        re.compile(r"^deqp-vk\.mesh_shader\.nv\."),
    ),
    FilterRule(
        "nv_device_generated_commands",
        "vendor",
        "VK_NV_device_generated_commands[_compute]",
        "NVIDIA proprietary DGC (cross-vendor VK_EXT_device_generated_commands is kept)",
        re.compile(r"^deqp-vk\.dgc\.nv\."),
    ),
    FilterRule(
        "nv_subgroup_partitioned",
        "vendor",
        "VK_NV_shader_subgroup_partitioned",
        "NVIDIA proprietary partitioned subgroup operations",
        re.compile(r"^deqp-vk\.subgroups\.partitioned\.|subgroup_partitioned"),
    ),
    FilterRule(
        "nv_raw_access_chains",
        "vendor",
        "VK_NV_raw_access_chains",
        "NVIDIA proprietary raw access chains SPIR-V extension",
        re.compile(r"raw_access_chain"),
    ),
    FilterRule(
        "nv_cooperative_matrix_v1_v2",
        "vendor",
        "VK_NV_cooperative_matrix / VK_NV_cooperative_matrix2",
        "NVIDIA proprietary cooperative matrix v1/v2 (KHR & KHR_maintenance1 kept)",
        re.compile(
            r"cooperative_matrix\.(?:nv\.|[^.]+\.workgroupscope\.|"
            r"[^.]+\.[^.]+\.(?:convert_nv|per_element_op(?:|_row_col|_struct|_mat)\.|"
            r"reduce_(?:sum|min)_(?:row|col|rowcol|2x2|row_changedim|col_changedim|rowcol_changedim)\.|"
            r"transpose\.|tensorlayout[1-5]d(?:clip)?\.|spacetodepth\.|"
            r"clamp(?:constant|toedge|repeat|mirrorrepeat)\.))",
        ),
    ),
    FilterRule(
        "nv_rt_lss_and_motion_blur",
        "vendor",
        "VK_NV_ray_tracing_{linear_swept_spheres,motion_blur}",
        "NVIDIA proprietary ray-tracing LSS and motion blur extensions",
        re.compile(
            r"^deqp-vk\.ray_tracing_pipeline\.linear_swept_spheres\.|"
            r"linear_swept_spheres|ray_tracing_motion_blur",
        ),
    ),
    FilterRule(
        "nv_shader_atomic_float16_vector",
        "vendor",
        "VK_NV_shader_atomic_float16_vector",
        "NVIDIA proprietary float16 vector atomics",
        re.compile(r"atomic.*(?:float16x[24]|f16vec[24])|atomic_float16_vector"),
    ),
    FilterRule(
        "nv_push_constant_bank",
        "vendor",
        "VK_NV_push_constant_bank",
        "NVIDIA proprietary push constant bank extension",
        re.compile(r"push_constant_bank"),
    ),
    FilterRule(
        "nv_other_extensions",
        "vendor",
        "VK_NV_* (shading_rate_image, exclusive_scissor, swizzle, coverage, etc.)",
        "Remaining NVIDIA-only Vulkan extensions (excludes DLSS VK_NVX_*)",
        re.compile(
            r"(?:^|[._])nv(?:$|[._])|_nv2?(?:$|[._])|"
            r"exclusive_scissor|representative_fragment|viewport_swizzle|"
            r"viewport_w_scaling|clip_space_w_scaling|coverage_modulation|"
            r"coverage_reduction|fragment_coverage_to_color|"
            r"dedicated_allocation_image_aliasing|inherited_viewport_scissor|"
            r"linear_color_attachment|optical_flow|"
            r"partitioned_acceleration_structure|cluster_acceleration_structure|"
            r"per_stage_descriptor_set|device_diagnostics_config|"
            r"memory_decompression|displacement_micromap|present_metering|"
            r"low_latency|command_buffer_inheritance|fragment_shading_rate_enums",
        ),
    ),
    # AMD proprietary extensions (excluding FSR)
    FilterRule(
        "amd_mixed_attachment_samples",
        "vendor",
        "VK_AMD_mixed_attachment_samples / VK_NV_framebuffer_mixed_samples",
        "Vendor-specific mixed color/depth attachment sample counts",
        re.compile(r"mixed_attachment_samples|framebuffer_mixed_samples"),
    ),
    FilterRule(
        "amd_image_load_store_lod",
        "vendor",
        "VK_AMD_shader_image_load_store_lod",
        "AMD proprietary storage image LOD load/store extension",
        re.compile(r"^deqp-vk\.image\.load_store_lod\."),
    ),
    FilterRule(
        "amd_other_extensions",
        "vendor",
        "VK_AMD_* (buffer_marker, trinary_minmax, gather_bias_lod, fmask, etc.)",
        "Remaining AMD proprietary Vulkan extensions",
        re.compile(
            r"(?:^|[._])(?:amd|amdx)(?:$|[._])|_(?:amd|amdx)(?:$|[._])|"
            r"^deqp-vk\.api\.buffer_marker\.|buffer_marker|"
            r"early_and_late|explicit_vertex_parameter|fragment_mask|"
            r"device_coherent_memory",
        ),
    ),
    # Intel proprietary extensions (excluding XeSS)
    FilterRule(
        "intel_extensions",
        "vendor",
        "VK_INTEL_*",
        "Intel proprietary Vulkan extensions",
        re.compile(r"(?:^|[._])intel(?:$|[._])|_intel(?:$|[._])"),
    ),
    # ARM / Qualcomm / Huawei / IMG / Mesa / Valve vendor-specific domains & extensions
    FilterRule(
        "arm_data_graph_and_tensors",
        "vendor",
        "VK_ARM_data_graph / VK_ARM_tensors / VK_ARM_performance_counters_by_region",
        "ARM proprietary ML data-graph, tensor, and region perf-counter extensions",
        re.compile(
            r"^deqp-vk\.(?:data_graph|tensor)\.|"
            r"performance_counters_by_region|_arm(?:$|[._])",
        ),
    ),
    FilterRule(
        "qcom_extensions",
        "vendor",
        "VK_QCOM_* (image_processing, multiview_per_view, fdm_offset)",
        "Qualcomm proprietary Vulkan extensions",
        re.compile(
            r"^deqp-vk\.image_processing\.|qcom|"
            r"multiview_per_view|fragment_density_map_offset",
        ),
    ),
    FilterRule(
        "huawei_valve_mesa_img_extensions",
        "vendor",
        "VK_{HUAWEI,VALVE,MESA,IMG}_*",
        "Huawei, Valve, Mesa, and IMG proprietary Vulkan extensions",
        re.compile(
            r"huawei|(?:^|[._])(?:valve|mesa)(?:$|[._])|_(?:valve|mesa)(?:$|[._])|"
            r"fragment_density_map_layered|image_alignment_control|"
            r"img_filter_cubic|img_format_pvrtc|img_relaxed_line",
        ),
    ),
)

DXVK_EXCLUSION_RULES: tuple[FilterRule, ...] = (
    FilterRule(
        "dxvk_transform_feedback",
        "dxvk",
        "VK_EXT_transform_feedback",
        "D3D11 Stream Output translation (DXVK-only)",
        re.compile(r"^deqp-vk\.transform_feedback\.|transform_feedback"),
    ),
    FilterRule(
        "dxvk_conditional_rendering",
        "dxvk",
        "VK_EXT_conditional_rendering",
        "D3D11 predication translation (DXVK-only)",
        re.compile(r"^deqp-vk\.conditional_rendering\.|conditional_rendering"),
    ),
    FilterRule(
        "dxvk_graphics_pipeline_library",
        "dxvk",
        "VK_EXT_graphics_pipeline_library",
        "DXVK shader-stutter GPL path (VK_KHR_pipeline_library for RT is kept)",
        re.compile(
            r"^deqp-vk\.pipeline\.(?:pipeline_library|fast_linked_library)\.|"
            r"graphics_pipeline_library|fast_linked_library|"
            r"(?:\.|_)(?:fast_gpl|optimized_gpl|gpl_fast|gpl_opt)(?:$|[._])|"
            r"(?<!ray_tracing_pipeline)\.pipeline_library\.",
        ),
    ),
    FilterRule(
        "dxvk_mutable_descriptor_type",
        "dxvk",
        "VK_EXT_mutable_descriptor_type / VK_VALVE_mutable_descriptor_type",
        "D3D12 untyped descriptor heap translation (vkd3d-proton/DXVK-only)",
        re.compile(
            r"mutable_descriptor|"
            r"binding_model\.shader_access\..*\.mutable\.|"
            r"sparse_resources\..*\.mutable\.",
        ),
    ),
    FilterRule(
        "dxvk_custom_border_color",
        "dxvk",
        "VK_EXT_custom_border_color / VK_EXT_border_color_swizzle",
        "D3D arbitrary float border color & swizzle compatibility (DXVK-only)",
        re.compile(r"custom_border_color|border_color_swizzle"),
    ),
    FilterRule(
        "dxvk_provoking_vertex",
        "dxvk",
        "VK_EXT_provoking_vertex",
        "D3D/OpenGL first-vs-last provoking vertex emulation (DXVK-only)",
        re.compile(r"provoking_vertex"),
    ),
    FilterRule(
        "dxvk_depth_clip_enable_control",
        "dxvk",
        "VK_EXT_depth_clip_enable / VK_EXT_depth_clip_control",
        "D3D decoupled depth clip/clamp & GL [-1,1] NDC emulation (DXVK-only)",
        re.compile(r"depth_clip_enable|depth_clip_control"),
    ),
    FilterRule(
        "dxvk_depth_bias_control",
        "dxvk",
        "VK_EXT_depth_bias_control",
        "D3D11 exact depth-bias representation control (DXVK-only)",
        re.compile(r"depth_bias_control"),
    ),
    FilterRule(
        "dxvk_conservative_rasterization",
        "dxvk",
        "VK_EXT_conservative_rasterization",
        "D3D11.3/12 conservative rasterization translation (DXVK-only)",
        re.compile(r"conservative_raster"),
    ),
    FilterRule(
        "dxvk_non_seamless_cube_map",
        "dxvk",
        "VK_EXT_non_seamless_cube_map",
        "Legacy D3D9/GL non-seamless cubemap sampling (DXVK-only)",
        re.compile(r"non_seamless"),
    ),
    FilterRule(
        "dxvk_legacy_dithering_and_vertex",
        "dxvk",
        "VK_EXT_legacy_dithering / VK_EXT_legacy_vertex_attributes",
        "Legacy D3D9/GL dithering and unaligned vertex attributes (DXVK-only)",
        re.compile(r"legacy_dithering|legacy_vertex|(?:\.|_)dithering(?:\.|_|$)"),
    ),
)

PLATFORM_EXCLUSION_RULES: tuple[FilterRule, ...] = (
    FilterRule(
        "platform_vulkan_video",
        "platform",
        "VK_KHR_video_*",
        "Vulkan Video decode/encode/profiles/usage (Apple exposes Media Engine via VideoToolbox, not Metal)",
        re.compile(
            r"^deqp-vk\.video\.|video_(?:decode|encode|maintenance|usage_bits)|long_labels_video_decode",
        ),
    ),
    FilterRule(
        "platform_protected_memory",
        "platform",
        "VK_MEMORY_PROPERTY_PROTECTED_BIT / VK_EXT_pipeline_protected_access",
        "Protected-memory DRM paths & pipelineProtectedAccess (handled in Blacksmith; Apple restricts DRM to AVFoundation)",
        re.compile(
            r"^deqp-vk\.protected_memory\.|pipeline_protected_flag|pipeline_protected_access|"
            r"protected_memory_features|create_protected|"
            r"create_device_queue2_(?:two_queues|all_protected|all_unprotected|split|all_families|all_combinations)|"
            r"query_protected_capabilities|\.protected(?:\.|$)",
        ),
    ),
    FilterRule(
        "platform_drm_format_modifiers_and_dmabuf",
        "platform",
        "VK_EXT_image_drm_format_modifier / VK_EXT_external_memory_dma_buf",
        "Linux kernel DRM format modifiers and DMA-BUF memory sharing",
        re.compile(r"^deqp-vk\.drm_format_modifiers\.|drm_format_mod|dma_buf"),
    ),
    FilterRule(
        "platform_non_macos_wsi",
        "platform",
        "VK_KHR_{android,xcb,xlib,wayland}_surface / VK_EXT_{direct_mode,acquire_drm}_display / VK_GOOGLE_{display_timing,surfaceless_query}",
        "Non-macOS WSI backends (Android/XCB/Xlib/Wayland/Linux DRM-KMS/Google; metal, win32, headless & direct kept)",
        re.compile(
            r"wsi\.(?:android|xcb|xlib|wayland|direct_drm|acquire_drm_display)\.|"
            r"swapchain_mutable\.(?:android|xcb|xlib|wayland|direct_drm)\.|"
            r"frame_boundary\.android\.|"
            r"[._](?:android|xcb|xlib|wayland|direct_drm)_wsi|"
            r"\.(?:xcb|xlib|wayland|direct_drm|acquire_drm_display)(?:$|[._])|"
            r"wsi\.(?:metal|headless|direct)\.full_screen_exclusive\.|"
            r"display_timing|surfaceless",
        ),
    ),
    FilterRule(
        "platform_android_ahb",
        "platform",
        "VK_ANDROID_external_memory_android_hardware_buffer / VK_ANDROID_external_format_resolve",
        "Android AHardwareBuffer external memory and external format resolve",
        re.compile(
            r"android_hardware_buffer|external_format_resolve|[._]ahb(?:_|\.|(?=$))|"
            r"ahardwarebuffer|[._]android(?:$|[._])",
        ),
    ),
    FilterRule(
        "platform_fuchsia_qnx_other_os",
        "platform",
        "VK_FUCHSIA_external_* / VK_QNX_external_memory_screen_buffer / VK_{GGP,OHOS,EXT_directfb}_*",
        "Fuchsia Zircon, QNX Screen, GGP, OHOS, and DirectFB OS-specific extensions",
        re.compile(
            r"zircon|fuchsia|[._](?:qnx|ohos|ggp|directfb)(?:$|[._])|screen_buffer_features_qnx",
        ),
    ),
    FilterRule(
        "platform_posix_fd_and_sync_fd",
        "platform",
        "VK_KHR_external_{memory,semaphore,fence}_fd / SYNC_FD",
        "Linux/POSIX FD & sync_file handles (macOS/Metal uses VK_EXT_external_memory_metal / IOSurface / MTLSharedEvent)",
        re.compile(
            r"opaque_fd|sync_fd|(?:binary_semaphore|timeline_semaphore|semaphore_fence)_fd(?:$|[._])",
        ),
    ),
    FilterRule(
        "platform_win32_kernel_external_handles",
        "platform",
        "VK_KHR_external_{memory,semaphore,fence}_win32 / D3DKMT",
        "Windows NT / WDDM KMT kernel handle sharing (non-macOS; Win32 WSI surface wsi.win32 is kept)",
        re.compile(
            r"opaque_win32|win32_kmt|d3d12_fence|"
            r"(?:binary_semaphore|timeline_semaphore|semaphore_fence)_win32(?:_kmt)?(?:$|[._])",
        ),
    ),
)

ALL_RULES: tuple[FilterRule, ...] = (
    VENDOR_EXCLUSION_RULES + DXVK_EXCLUSION_RULES + PLATFORM_EXCLUSION_RULES
)


def match_exclusion(case_name: str) -> FilterRule | None:
    low = case_name.lower()
    if UPSCALER_ALLOWLIST.search(low):
        return None
    for rule in ALL_RULES:
        if rule.pattern.search(low):
            return rule
    return None


def run_self_test() -> int:
    must_keep = (
        # Core / KHR / cross-vendor supported tests that MUST NOT be filtered
        "dEQP-VK.mesh_shader.ext.misc.single_triangle",
        "dEQP-VK.ray_tracing_pipeline.pipeline_library.configurations.multithreaded_compilation.s0_l0",
        "dEQP-VK.api.copy_and_blit.copy_memory_indirect.mandatory_formats.memory_to_image",
        "dEQP-VK.api.copy_and_blit.core.use_after_copy.a1r5g5b5_unorm_pack16.general.32x32x1_3d_img",
        "dEQP-VK.image.atomic_operations.add.1d.notransfer.normal_read.normal_img.r32f_end_result",
        "dEQP-VK.binding_model.descriptor_update.samplerless.sampled_img_sampler_destroyed_compute",
        "dEQP-VK.rasterization.primitives.line_rasterization.rectangular",
        "dEQP-VK.rasterization.rasterization_order_attachment_access.color.single_subpass",
        "dEQP-VK.compute.pipeline.cooperative_matrix.khr_a.subgroupscope.reduce_sum_row_maint1.float16",
        "dEQP-VK.compute.pipeline.cooperative_matrix.khr_a.subgroupscope.per_element_op_maint1.float16",
        "dEQP-VK.compute.pipeline.cooperative_matrix.khr_a.subgroupscope.transpose_maint1.float16",
        "dEQP-VK.dgc.ext.graphics.misc.fast_lib_dynamic_fsr_sample_shading_second",
        "dEQP-VK.ray_query.opacity_micromap.basic.2state",
        # DLSS / FSR / XeSS explicit allowlist
        "dEQP-VK.api.info.get_physical_device_properties2.features.nvx_binary_import",
        "dEQP-VK.api.info.get_physical_device_properties2.features.nvx_image_view_handle",
        # macOS / Wine / Headless / Direct-display WSI & Metal/Host external memory MUST be kept
        "dEQP-VK.wsi.metal.surface.create",
        "dEQP-VK.wsi.win32.surface.create",
        "dEQP-VK.wsi.win32.full_screen_exclusive.allowed",
        "dEQP-VK.wsi.headless.surface.create",
        "dEQP-VK.wsi.direct.surface.create",
        "dEQP-VK.wsi.display.get_display_properties",
        "dEQP-VK.wsi.display_control.display_power_control",
        "dEQP-VK.image.swapchain_mutable.metal.r8g8b8a8_unorm_r8g8b8a8_srgb_clear_color",
        "dEQP-VK.image.swapchain_mutable.win32.r8g8b8a8_unorm_r8g8b8a8_srgb_clear_color",
        "dEQP-VK.image.swapchain_mutable.headless.r8g8b8a8_unorm_r8g8b8a8_srgb_clear_color",
        "dEQP-VK.image.swapchain_mutable.direct.r8g8b8a8_unorm_r8g8b8a8_srgb_clear_color",
        "dEQP-VK.api.external.memory.mtlbuffer.dedicated.buffer.bind_export_import_bind",
        "dEQP-VK.api.external.memory.mtltexture.dedicated.image.bind_export_import_bind",
        "dEQP-VK.api.external.misc.zero_handle_memory",
        "dEQP-VK.memory.external_memory_host.simple_allocation.minImportedHostPointerAlignment_x1",
        "dEQP-VK.synchronization.signal_order.shared_binary_semaphore.write_blit_image_read_blit_image.image_128_r32_uint",
    )
    must_drop = (
        ("dEQP-VK.cooperative_vector.matmul.basic", "nv_cooperative_vector"),
        ("dEQP-VK.mesh_shader.nv.in_out.32_bits_only.permutation_0.mesh_only", "nv_mesh_shader"),
        ("dEQP-VK.dgc.nv.compute.general", "nv_device_generated_commands"),
        ("dEQP-VK.subgroups.partitioned.graphics.subgroup_partitioned_add", "nv_subgroup_partitioned"),
        ("dEQP-VK.spirv_assembly.instruction.compute.raw_access_chains.buf", "nv_raw_access_chains"),
        ("dEQP-VK.compute.pipeline.cooperative_matrix.khr_a.subgroupscope.convert_nv_dst_khr_a.fp16", "nv_cooperative_matrix_v1_v2"),
        ("dEQP-VK.compute.pipeline.cooperative_matrix.khr_a.subgroupscope.per_element_op.fp16", "nv_cooperative_matrix_v1_v2"),
        ("dEQP-VK.ray_tracing_pipeline.linear_swept_spheres.basic", "nv_rt_lss_and_motion_blur"),
        ("dEQP-VK.glsl.atomic_operations.add_f16vec2_compute", "nv_shader_atomic_float16_vector"),
        ("dEQP-VK.binding_model.push_constant_bank.basic", "nv_push_constant_bank"),
        ("dEQP-VK.dynamic_state.monolithic.compute_transfer.single.compute.exclusive_scissor_nv.after", "nv_other_extensions"),
        ("dEQP-VK.pipeline.monolithic.multisample.mixed_attachment_samples.color_4_depth_1", "amd_mixed_attachment_samples"),
        ("dEQP-VK.image.load_store_lod.2d.r32f", "amd_image_load_store_lod"),
        ("dEQP-VK.api.buffer_marker.basic", "amd_other_extensions"),
        ("dEQP-VK.glsl.texture_gather.graphics.basic.2d.rgba8.base_level.level_1_amd_bias", "amd_other_extensions"),
        ("dEQP-VK.spirv_assembly.instruction.amd_trinary_minmax.max3.f16.scalar", "amd_other_extensions"),
        ("dEQP-VK.api.device_init.create_device_unsupported_features.performance_query_intel", "intel_extensions"),
        ("dEQP-VK.data_graph.basic.submit_pipeline.tosa", "arm_data_graph_and_tensors"),
        ("dEQP-VK.tensor.basic_access.r8_bool", "arm_data_graph_and_tensors"),
        ("dEQP-VK.image_processing.graphics.sample_weighted", "qcom_extensions"),
        ("dEQP-VK.renderpasses.renderpass2.multiview_per_view.render_areas.basic", "qcom_extensions"),
        ("dEQP-VK.image.extended_usage_bit_compatibility.image_format_properties.linear_invocation_mask_bit_huawei", "huawei_valve_mesa_img_extensions"),
        ("dEQP-VK.transform_feedback.simple.multistream_0", "dxvk_transform_feedback"),
        ("dEQP-VK.conditional_rendering.draw.condition_host_memory_expect_noop", "dxvk_conditional_rendering"),
        ("dEQP-VK.pipeline.pipeline_library.blend.clamp.b8g8r8a8_snorm", "dxvk_graphics_pipeline_library"),
        ("dEQP-VK.pipeline.fast_linked_library.stencil.format.d16_unorm_s8_uint", "dxvk_graphics_pipeline_library"),
        ("dEQP-VK.renderpasses.dynamic_rendering.graphics_pipeline_library.dedicated_allocation.attachment.1.1", "dxvk_graphics_pipeline_library"),
        ("dEQP-VK.binding_model.mutable_descriptor.basic", "dxvk_mutable_descriptor_type"),
        ("dEQP-VK.binding_model.descriptor_buffer.sparse_binding_buffer.custom_border_color", "dxvk_custom_border_color"),
        ("dEQP-VK.rasterization.provoking_vertex.draw.default.line_list", "dxvk_provoking_vertex"),
        ("dEQP-VK.pipeline.monolithic.depth.depth_clip_control.d16_unorm_always", "dxvk_depth_clip_enable_control"),
        ("dEQP-VK.rasterization.depth_bias_control.d16_unorm.float_exact", "dxvk_depth_bias_control"),
        ("dEQP-VK.pipeline.monolithic.extended_dynamic_state.after_pipelines.conservative_rasterization_mode_disabled", "dxvk_conservative_rasterization"),
        ("dEQP-VK.texture.filtering.cube.combinations.linear.non_seamless", "dxvk_non_seamless_cube_map"),
        ("dEQP-VK.pipeline.monolithic.vertex_input.legacy_vertex_attributes.stride_1_byte", "dxvk_legacy_dithering_and_vertex"),
        # Non-macOS platform exclusions
        ("dEQP-VK.video.decode.h264.basic", "platform_vulkan_video"),
        ("dEQP-VK.image.extended_usage_bit_compatibility.image_format_properties2.r8g8b8a8_unorm_optimal_video_encode_src_bit_khr", "platform_vulkan_video"),
        ("dEQP-VK.api.buffer_memory_requirements.create_no_flags.ext_mem_flags_excluded.method1.video_usage_bits", "platform_vulkan_video"),
        ("dEQP-VK.protected_memory.buffer.copy.basic", "platform_protected_memory"),
        ("dEQP-VK.pipeline.monolithic.image.dedicated_allocation.sampling_type.combined.view_type.1d.format.r16_sfloat.count_1.size.pipeline_protected_flag_1x1", "platform_protected_memory"),
        ("dEQP-VK.api.device_init.create_device_queue2_all_unprotected.basic", "platform_protected_memory"),
        ("dEQP-VK.wsi.metal.surface.query_protected_capabilities", "platform_protected_memory"),
        ("dEQP-VK.drm_format_modifiers.bound_to_dma_buf.a1b5g5r5_unorm_pack16", "platform_drm_format_modifiers_and_dmabuf"),
        ("dEQP-VK.api.info.get_physical_device_properties2.pnext_format_properties.r8g8b8a8_unorm.drm_format_mod_1", "platform_drm_format_modifiers_and_dmabuf"),
        ("dEQP-VK.synchronization.cross_instance.dedicated.write_blit_image_read_blit_image.image_128_r32_uint_dma_buf", "platform_drm_format_modifiers_and_dmabuf"),
        ("dEQP-VK.wsi.android.surface.create", "platform_non_macos_wsi"),
        ("dEQP-VK.wsi.xcb.surface.create", "platform_non_macos_wsi"),
        ("dEQP-VK.wsi.xlib.surface.create", "platform_non_macos_wsi"),
        ("dEQP-VK.wsi.wayland.surface.create", "platform_non_macos_wsi"),
        ("dEQP-VK.wsi.direct_drm.surface.create", "platform_non_macos_wsi"),
        ("dEQP-VK.wsi.acquire_drm_display.acquire_drm_display", "platform_non_macos_wsi"),
        ("dEQP-VK.image.swapchain_mutable.wayland.r8g8b8a8_unorm_r8g8b8a8_srgb_clear_color", "platform_non_macos_wsi"),
        ("dEQP-VK.wsi.metal.full_screen_exclusive.allowed", "platform_non_macos_wsi"),
        ("dEQP-VK.wsi.metal.display_timing.fifo.display_timing", "platform_non_macos_wsi"),
        ("dEQP-VK.wsi.metal.surface.query_present_modes_surfaceless", "platform_non_macos_wsi"),
        ("dEQP-VK.synchronization2.internally_synchronized_queues.android_wsi_small2", "platform_non_macos_wsi"),
        ("dEQP-VK.draw.dynamic_rendering.primary_cmd_buff.ahb_external_format_resolve.clear.AHARDWAREBUFFER_FORMAT_B8G8R8A8_UNORM", "platform_android_ahb"),
        ("dEQP-VK.api.external.memory.android_hardware_buffer.dedicated.buffer.info", "platform_android_ahb"),
        ("dEQP-VK.synchronization2.cross_instance.suballocated.write_update_index_buffer_read_index_input.buffer_20_timeline_semaphore_zircon_handle", "platform_fuchsia_qnx_other_os"),
        ("dEQP-VK.api.device_init.create_device_unsupported_features.external_memory_screen_buffer_features_qnx", "platform_fuchsia_qnx_other_os"),
        ("dEQP-VK.api.external.fence.opaque_fd.dup2_permanent", "platform_posix_fd_and_sync_fd"),
        ("dEQP-VK.api.external.semaphore.sync_fd.export_import", "platform_posix_fd_and_sync_fd"),
        ("dEQP-VK.synchronization.cross_instance.dedicated.write_blit_image_read_blit_image.image_128_r32_uint_binary_semaphore_fd", "platform_posix_fd_and_sync_fd"),
        ("dEQP-VK.api.external.memory.opaque_win32_kmt.dedicated.buffer.info", "platform_win32_kernel_external_handles"),
        ("dEQP-VK.synchronization2.signal_order.shared_timeline_semaphore.write_ssbo_vertex_read_vertex_input.buffer_262144_opaque_win32", "platform_win32_kernel_external_handles"),
    )

    errs: list[str] = []
    for case in must_keep:
        hit = match_exclusion(case)
        if hit is not None:
            errs.append(f"FALSE POSITIVE: kept case {case!r} matched rule {hit.rule_id!r}")
    for case, expected_id in must_drop:
        hit = match_exclusion(case)
        if hit is None:
            errs.append(f"MISSED DROP: {case!r} was not matched (expected {expected_id!r})")
        elif hit.rule_id != expected_id:
            errs.append(f"WRONG RULE: {case!r} matched {hit.rule_id!r}, expected {expected_id!r}")

    if errs:
        for e in errs:
            print(f"[FAIL] {e}", file=sys.stderr)
        return 1
    print(
        f"[PASS] build_cts_caselist self-test verified "
        f"({len(must_keep)}/{len(must_keep)} keep, {len(must_drop)}/{len(must_drop)} drop, "
        f"{len(VENDOR_EXCLUSION_RULES)} vendor + {len(DXVK_EXCLUSION_RULES)} DXVK + "
        f"{len(PLATFORM_EXCLUSION_RULES)} platform rules)"
    )
    return 0


def _filter_chunk(cases: list[str]) -> tuple[list[str], dict[str, int], int, int, int]:
    kept: list[str] = []
    rc: dict[str, int] = {}
    rv = rd = rp = 0
    for case in cases:
        hit = match_exclusion(case)
        if hit is not None:
            rc[hit.rule_id] = rc.get(hit.rule_id, 0) + 1
            if hit.category == "vendor":
                rv += 1
            elif hit.category == "dxvk":
                rd += 1
            else:
                rp += 1
        else:
            kept.append(case)
    return kept, rc, rv, rd, rp


def build_caselist(mustpass_root: Path, out_dir: Path) -> int:
    vk_default = mustpass_root / "vk-default.txt"
    if not vk_default.is_file():
        print(f"[FAIL] upstream vk-default.txt not found at {vk_default}", file=sys.stderr)
        return 1

    rel_files = [ln.strip() for ln in vk_default.read_text(encoding="utf-8").splitlines() if ln.strip()]
    out_dir.mkdir(parents=True, exist_ok=True)
    sub_root = out_dir / "vk-blacksmith"
    sub_root.mkdir(parents=True, exist_ok=True)

    # Read upstream files and shard large files into 32k-line chunks for parallel filtering
    chunk_size = 32768
    file_entries: list[tuple[str, str, int, int, int]] = []  # (rel, domain, file_total, start_idx, end_idx)
    chunks: list[list[str]] = []
    for rel in rel_files:
        src = mustpass_root / rel
        if not src.is_file():
            continue
        domain = rel.split("/")[1].replace(".txt", "")
        cases = [ln.strip() for ln in src.read_text(encoding="utf-8").splitlines() if ln.strip()]
        start_idx = len(chunks)
        for off in range(0, len(cases), chunk_size):
            chunks.append(cases[off : off + chunk_size])
        file_entries.append((rel, domain, len(cases), start_idx, len(chunks)))

    workers = max(1, min(os.cpu_count() or 4, 16))
    with ProcessPoolExecutor(max_workers=workers) as ex:
        results = list(ex.map(_filter_chunk, chunks))

    kept_index: list[str] = []
    rule_counts: Counter[str] = Counter()
    dom_before: Counter[str] = Counter()
    dom_after: Counter[str] = Counter()
    total_before = 0
    total_after = 0
    removed_vendor = 0
    removed_dxvk = 0
    removed_platform = 0
    dropped_files: list[tuple[str, int]] = []

    for rel, domain, file_total, start_idx, end_idx in file_entries:
        total_before += file_total
        dom_before[domain] += file_total
        kept_lines: list[str] = []
        for ci in range(start_idx, end_idx):
            k, rc, rv, rd, rp = results[ci]
            kept_lines.extend(k)
            rule_counts.update(rc)
            removed_vendor += rv
            removed_dxvk += rd
            removed_platform += rp
        total_after += len(kept_lines)
        dom_after[domain] += len(kept_lines)

        # Mirror sub-path under vk-blacksmith/
        sub_rel = rel.removeprefix("vk-default/")
        dst_rel = f"vk-blacksmith/{sub_rel}"
        dst_path = out_dir / dst_rel
        if kept_lines:
            dst_path.parent.mkdir(parents=True, exist_ok=True)
            dst_path.write_text("\n".join(kept_lines) + "\n", encoding="utf-8")
            kept_index.append(dst_rel)
        else:
            if dst_path.is_file():
                dst_path.unlink()
            dropped_files.append((rel, file_total))

    index_path = out_dir / "vk-blacksmith.txt"
    index_path.write_text("\n".join(kept_index) + "\n", encoding="utf-8")

    # Emit transparent per-rule audit report alongside vk-blacksmith.txt
    removed_total = removed_vendor + removed_dxvk + removed_platform
    md = [
        "# Blacksmith C4 — Filtered CTS Caselist Report (`vk-blacksmith.txt`)",
        "",
        f"- **Upstream Source (read-only):** `{vk_default}` (`{len(rel_files)}` files, `{total_before:,}` cases)",
        f"- **Generated Index:** `{index_path}` (`{len(kept_index)}` files, `{total_after:,}` cases)",
        f"- **Total Removed:** `{removed_total:,}` (`{100.0 * removed_total / max(1, total_before):.2f}%`)"
        f" — Vendor-specific: `{removed_vendor:,}` | DXVK-only: `{removed_dxvk:,}` | Non-macOS platform: `{removed_platform:,}`",
        "- **Explicit Allowlist:** DLSS (`VK_NVX_binary_import`, `VK_NVX_image_view_handle`), FSR, XeSS, "
        "`VK_EXT_mesh_shader`, `VK_KHR_pipeline_library` (RT), `VK_KHR_copy_memory_indirect`, "
        "`VK_KHR_cooperative_matrix[_maintenance1]`, `VK_KHR_line_rasterization`, "
        "`wsi.metal`, `wsi.win32`, `wsi.headless`, `wsi.direct` (`VK_KHR_display`), "
        "`VK_EXT_external_memory_metal` (`mtlbuffer`/`mtltexture`), and `VK_EXT_external_memory_host`.",
        "",
        "## Removals by Rule",
        "| Category | Rule | Extension | Removed | Reason |",
        "| :--- | :--- | :--- | ---: | :--- |",
    ]
    for rule in ALL_RULES:
        md.append(
            f"| `{rule.category}` | `{rule.rule_id}` | `{rule.extension}` | "
            f"{rule_counts[rule.rule_id]:,} | {rule.reason} |"
        )
    if dropped_files:
        md.extend(["", "## Fully Removed Mustpass Files", "| File | Cases Removed |", "| :--- | ---: |"])
        for rf, cnt in dropped_files:
            md.append(f"| `{rf}` | {cnt:,} |")

    md.extend(["", "## Domains Reduced by Filtering", "| Domain | Before | After | Removed |", "| :--- | ---: | ---: | ---: |"])
    for dom in sorted(dom_before.keys()):
        rem = dom_before[dom] - dom_after[dom]
        if rem > 0:
            md.append(f"| `{dom}` | {dom_before[dom]:,} | {dom_after[dom]:,} | {rem:,} |")

    report_path = out_dir / "vk-blacksmith-filter-report.md"
    report_path.write_text("\n".join(md) + "\n", encoding="utf-8")

    print(
        f"[OK] Built {index_path}: {total_after:,} / {total_before:,} cases kept "
        f"({len(kept_index)}/{len(rel_files)} files; removed {removed_vendor:,} vendor + "
        f"{removed_dxvk:,} DXVK-only + {removed_platform:,} non-macOS = {removed_total:,} total)"
    )
    print(f"[OK] Report -> {report_path}")
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Build Blacksmith-scoped Khronos Vulkan CTS caselist")
    ap.add_argument("--self-test", action="store_true", help="Run positive/negative rule self-tests and exit")
    ap.add_argument(
        "--mustpass-root",
        default=None,
        help="Path to upstream vk-gl-cts mustpass/main directory (read-only)",
    )
    ap.add_argument(
        "--out-dir",
        default=None,
        help="Output directory for vk-blacksmith.txt (default: build/cts)",
    )
    args = ap.parse_args(argv)

    if args.self_test:
        return run_self_test()

    repo_root = Path(__file__).resolve().parent.parent
    mustpass_root = (
        Path(args.mustpass_root).expanduser().resolve()
        if args.mustpass_root
        else (repo_root.parent / "tools/vk-gl-cts/external/vulkancts/mustpass/main").resolve()
    )
    out_dir = (
        Path(args.out_dir).expanduser().resolve()
        if args.out_dir
        else (repo_root / "build/cts").resolve()
    )
    return build_caselist(mustpass_root, out_dir)


if __name__ == "__main__":
    raise SystemExit(main())
