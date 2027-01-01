# radv.amdd: the sources of Mesa's RADV (src/amd/vulkan/meson.build,
# libradv_files without the LLVM backend) relative to src/amd/vulkan, the
# amdgpu winsys, and what the library takes from the Vulkan runtime and
# util beyond their linklibs.

AROS_RADV_C_SOURCES := \
    layers/radv_app_workarounds \
    layers/radv_ctx_roll_layer \
    layers/radv_rmv_layer \
    layers/radv_rra_layer \
    layers/radv_sqtt_layer \
    layers/radv_utrace_layer \
    meta/radv_meta \
    meta/radv_meta_astc_decode \
    meta/radv_meta_blit \
    meta/radv_meta_blit2d \
    meta/radv_meta_buffer \
    meta/radv_meta_bufimage \
    meta/radv_meta_clear \
    meta/radv_meta_clear_hiz \
    meta/radv_meta_copy \
    meta/radv_meta_copy_indirect_cs \
    meta/radv_meta_copy_indirect_fs \
    meta/radv_meta_copy_vrs_htile \
    meta/radv_meta_dcc_retile \
    meta/radv_meta_decompress \
    meta/radv_meta_etc_decode \
    meta/radv_meta_fast_clear \
    meta/radv_meta_fmask_copy \
    meta/radv_meta_fmask_expand \
    meta/radv_meta_resolve \
    meta/radv_meta_resolve_cs \
    meta/radv_meta_resolve_fs \
    nir/radv_meta_nir \
    nir/radv_nir_export_multiview \
    nir/radv_nir_lower_abi \
    nir/radv_nir_lower_call_abi \
    nir/radv_nir_lower_cooperative_matrix \
    nir/radv_nir_lower_descriptors \
    nir/radv_nir_lower_fs_barycentric \
    nir/radv_nir_lower_fs_intrinsics \
    nir/radv_nir_lower_hit_attrib_derefs \
    nir/radv_nir_lower_immediate_samplers \
    nir/radv_nir_lower_intrinsics_early \
    nir/radv_nir_lower_io \
    nir/radv_nir_lower_opt_fs_frag_pos \
    nir/radv_nir_lower_primitive_shading_rate \
    nir/radv_nir_lower_printf \
    nir/radv_nir_lower_ray_queries \
    nir/radv_nir_lower_vs_inputs \
    nir/radv_nir_opt_fs_builtins \
    nir/radv_nir_opt_tid_function \
    nir/radv_nir_remap_color_attachment \
    nir/radv_nir_rt_common \
    nir/radv_nir_rt_stage_common \
    nir/radv_nir_rt_stage_cps \
    nir/radv_nir_rt_stage_functions \
    nir/radv_nir_rt_stage_monolithic \
    nir/radv_nir_rt_traversal_shader \
    nir/radv_nir_trim_fs_exports \
    tools/radv_debug_hang \
    tools/radv_debug_nir \
    tools/radv_debug \
    tools/radv_rmv \
    tools/radv_rra_gfx10_3 \
    tools/radv_rra_gfx12 \
    tools/radv_rra \
    tools/radv_spm \
    tools/radv_sqtt \
    radv_acceleration_structure \
    radv_android \
    radv_anti_lag \
    radv_buffer \
    radv_buffer_view \
    radv_cmd_buffer \
    radv_cp_dma \
    radv_cp_reg_shadowing \
    radv_cs \
    radv_device \
    radv_device_memory \
    radv_descriptors \
    radv_descriptor_pool \
    radv_descriptor_set \
    radv_descriptor_update_template \
    radv_dgc \
    radv_event \
    radv_formats \
    radv_host_image_copy \
    radv_image \
    radv_image_view \
    radv_instance \
    radv_perfcounter \
    radv_physical_device \
    radv_pipeline \
    radv_pipeline_binary \
    radv_pipeline_cache \
    radv_pipeline_compute \
    radv_pipeline_graphics \
    radv_pipeline_layout \
    radv_pipeline_rt \
    radv_queue \
    radv_sampler \
    radv_sdma \
    radv_shader \
    radv_shader_args \
    radv_shader_info \
    radv_shader_object \
    radv_query \
    radv_video \
    radv_video_enc \
    radv_wsi

AROS_RADV_WINSYS_SOURCES := \
    winsys/amdgpu/radv_amdgpu_bo \
    winsys/amdgpu/radv_amdgpu_cs \
    winsys/amdgpu/radv_amdgpu_winsys

# relative to src/vulkan/runtime: the syncobj sync type and the sync
# provider over libdrm (only built where libdrm is), and the runtime's
# acceleration structure build and texture decompression,
# which need the glslang-built shaders of gen-spv.sh.
AROS_RADV_RUNTIME_SOURCES := \
    vk_drm_syncobj \
    vk_acceleration_structure \
    vk_texcompress_astc \
    vk_texcompress_etc2

# relative to src/util: the sync provider over libdrm and xmlconfig for
# the drirc options (both only built where libdrm is)
AROS_RADV_UTIL_SOURCES := \
    u_sync_provider \
    xmlconfig
