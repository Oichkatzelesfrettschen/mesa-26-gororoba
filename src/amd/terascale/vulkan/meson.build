# Copyright © 2024 Vitaliy Triang3l Kuzmin

# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:

# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.

# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

terakan_entrypoints = custom_target(
  'terakan_entrypoints',
  input : [vk_entrypoints_gen, vk_api_xml],
  output : ['terakan_entrypoints.h', 'terakan_entrypoints.c'],
  command : [
    prog_python, '@INPUT0@',
    '--xml', '@INPUT1@',
    '--proto',
    '--weak',
    '--out-h', '@OUTPUT0@',
    '--out-c', '@OUTPUT1@',
    '--prefix', 'terakan',
    vulkan_gen_beta_arg,
  ],
  depend_files : vk_entrypoints_gen_depend_files,
)

libterakan_files = files(
  'meta/terakan_meta.c',
  'meta/terakan_meta.h',
  'meta/terakan_meta_2d.c',
  'meta/terakan_meta_clear.c',
  'meta/terakan_meta_copy_buffer_image.c',
  'meta/terakan_meta_copy_expand_3x.c',
  'meta/terakan_meta_copy_image.c',
  'meta/terakan_meta_query_accum.c',
  'meta/terakan_meta_query_copy.c',
  'nir/terakan_nir.h',
  'nir/terakan_nir_alu.c',
  'nir/terakan_nir_buffer.c',
  'nir/terakan_nir_compact_fragment_data_locations.c',
  'nir/terakan_nir_active_mask.c',
  'nir/terakan_nir_apply_pipeline_layout.c',
  'nir/terakan_nir_lower_abi.c',
  'nir/terakan_nir_lower_bindings.c',
  'nir/terakan_nir_lower_bindings_internal.h',
  'nir/terakan_nir_image_atomic_reject.c',
  'nir/terakan_nir_lower_cmpxchg.c',
  'nir/terakan_nir_lower_subgroup_lds.c',
  'nir/terakan_nir_lower_tg4_view_swizzle.c',
  'nir/terakan_nir_lower_24bit_mul_hint.c',
  'nir/terakan_nir_wide_phi.c',
  'nir/terakan_nir_wide_phi.h',
  'terakan_barrier.c',
  'terakan_bo.c',
  'terakan_bo.h',
  'terakan_buffer.c',
  'terakan_buffer.h',
  'terakan_carrier_submit_scratch.h',
  'terakan_command_buffer.c',
  'terakan_command_buffer.h',
  'terakan_cp_dma.c',
  'terakan_cp_dma.h',
  'terakan_descriptor.c',
  'terakan_descriptor.h',
  'terakan_descriptor_set.c',
  'terakan_descriptor_set.h',
  'terakan_descriptor_set_layout.c',
  'terakan_descriptor_set_layout.h',
  'terakan_descriptor_set_layout_mask.h',
  'terakan_cube_layer_count.h',
  'terakan_tg4_metadata.h',
  'terakan_device.c',
  'terakan_device.h',
  'terakan_fix_ac_warmup.c',
  'terakan_fix_ac_warmup.h',
  'terakan_device_memory.c',
  'terakan_device_memory.h',
  'terakan_draw.c',
  'terakan_draw.h',
  'terakan_format.c',
  'terakan_format.h',
  'terakan_hw_state.c',
  'terakan_hw_state.h',
  'terakan_image.c',
  'terakan_image.h',
  'terakan_descriptor_dump.c',
  'terakan_descriptor_dump.h',
  'terakan_pm4_ib_dump.c',
  'terakan_pm4_ib_dump.h',
  'terakan_instance.c',
  'terakan_instance.h',
  'terakan_limits.h',
  'terakan_physical_device.c',
  'terakan_softfp64.c',
  'terakan_profile.c',
  'terakan_physical_device.h',
  'terakan_pipeline.c',
  'terakan_pipeline.h',
  'terakan_pipeline_compute.c',
  'terakan_pipeline_compute.h',
  'terakan_dispatch.c',
  'terakan_pipeline_graphics.c',
  'terakan_pipeline_graphics.h',
  'terakan_pipeline_layout.c',
  'terakan_pipeline_layout.h',
  'terakan_pipeline_key.c',
  'terakan_pipeline_key.h',
  'terakan_pipeline_cache.c',
  'terakan_pipeline_cache.h',
  'terakan_push_constants.c',
  'terakan_robustness_metadata.c',
  'terakan_robustness_metadata.h',
  'terakan_push_constants.h',
  'terakan_render_pass.c',
  'terakan_query.c',
  'terakan_query.h',
  'terakan_queue.c',
  'terakan_queue.h',
  'terakan_sampler.c',
  'terakan_sampler.h',
  'terakan_shader.c',
  'terakan_compute_resource.h',
  'terakan_shader.h',
  'terakan_spi_ps_input.h',
  'terakan_shader_sfn.cpp',
  'terakan_state.c',
  'terakan_state.h',
  'terakan_state_color.c',
  'terakan_state_color.h',
  'terakan_state_depth_stencil.c',
  'terakan_state_input_assembly.c',
  'terakan_state_input_assembly.h',
  'terakan_state_multisample.c',
  'terakan_state_rasterization.c',
  'terakan_state_rasterization.h',
  'terakan_sync_completion.c',
  'terakan_sync_completion.h',
  'terakan_dmabuf_carrier.c',
  'terakan_dmabuf_carrier.h',
  'terakan_palm_sync.c',
  'terakan_palm_sync.h',
  'terakan_carrier_queue.c',
  'terakan_carrier_queue.h',
  'terakan_vertex_input.c',
  'terakan_vertex_input.h',
  'terakan_wsi.c',
  'terakan_wsi.h',
)

libterakan_deps = [
  dep_thread,
  dep_dl,
  dep_m,
  idep_amd_terascale_common,
  idep_amd_terascale_compiler,
  idep_mesautil,
  idep_nir,
  idep_vulkan_util,
  idep_vulkan_wsi,
  idep_vulkan_runtime,
  idep_xmlconfig,
]

if with_platform_windows
  libterakan_files += files(
    'winsys/wddm/terakan_bo_wddm.c',
    'winsys/wddm/terakan_bo_wddm.h',
    'winsys/wddm/terakan_device_wddm.c',
    'winsys/wddm/terakan_device_wddm.h',
    'winsys/wddm/terakan_instance_wddm.c',
    'winsys/wddm/terakan_instance_wddm.h',
    'winsys/wddm/terakan_physical_device_wddm.c',
    'winsys/wddm/terakan_physical_device_wddm.h',
    'winsys/wddm/terakan_queue_wddm.c',
    'winsys/wddm/terakan_queue_wddm.h',
    'winsys/wddm/terakan_wddm_d3dkmthk.h',
  )
  libterakan_deps += [
    cc.find_library('cfgmgr32'),
    cc.find_library('dxgi'),
    cc.find_library('gdi32'),
  ]
elif system_has_kms_drm
  libterakan_files += files(
    'terakan_external_sync.c',
    'terakan_external_sync.h',
    'winsys/drm_radeon/terakan_bo_drm_radeon.c',
    'winsys/drm_radeon/terakan_bo_drm_radeon.h',
    'winsys/drm_radeon/terakan_device_drm_radeon.c',
    'winsys/drm_radeon/terakan_device_drm_radeon.h',
    'winsys/drm_radeon/terakan_instance_drm_radeon.c',
    'winsys/drm_radeon/terakan_instance_drm_radeon.h',
    'winsys/drm_radeon/terakan_physical_device_drm_radeon.c',
    'winsys/drm_radeon/terakan_physical_device_drm_radeon.h',
    'winsys/drm_radeon/terakan_queue_drm_radeon.c',
    'winsys/drm_radeon/terakan_queue_drm_radeon.h',
  )
  libterakan_deps += dep_libdrm
endif

# Evergreen/PALM has no native FP64; the shared soft-float64 GLSL library is
# compiled to a SPIR-V header at build time and converted to a cached NIR
# library lazily by terakan_physical_device_get_softfp64() in terakan_softfp64.c.
terakan_float64_spv_h = custom_target(
  'terakan_float64_spv.h',
  input : [glsl2spirv, float64_glsl_file],
  output : 'terakan_float64_spv.h',
  command : [
    prog_python, '@INPUT@', '@OUTPUT@',
    prog_glslang,
    '--vn', 'terakan_float64_spv_source',
    '--glsl-version', '450',
    '-Olib',
    glslang_depfile,
  ],
  depfile : 'terakan_float64_spv.h.d',
)

libvulkan_terascale = shared_library(
  'vulkan_terascale',
  [
    libterakan_files,
    terakan_entrypoints,
    terakan_float64_spv_h,
    sha1_h,
  ],
  vs_module_defs : vulkan_api_def,
  include_directories : [
    inc_include,
    inc_src,
    inc_mesa,
    inc_gallium,
    inc_gallium_aux,
    inc_amd,
    inc_amd_common,
    inc_compiler,
    inc_util,
  ],
  dependencies : libterakan_deps,
  c_args : [
    no_override_init_args,
    c_msvc_compat_args,
  ],
  cpp_args : [
    cpp_msvc_compat_args,
  ],
  link_args : [
    ld_args_build_id,
    ld_args_bsymbolic,
    ld_args_gc_sections,
    vulkan_icd_link_args,
  ],
  link_depends : vulkan_icd_link_depends,
  gnu_symbol_visibility : 'hidden',
  name_prefix : host_machine.system() == 'windows' ? '' : [],
  install : true,
)

icd_lib_path = join_paths(get_option('prefix'), get_option('libdir'))
icd_file_name = 'libvulkan_terascale.so'
if with_platform_windows
  icd_lib_path = join_paths(get_option('prefix'), get_option('bindir'))
  icd_file_name = 'vulkan_terascale.dll'
endif

terakan_icd_api_version = '1.1'

icd_command = [
  prog_python, '@INPUT0@',
  '--api-version', terakan_icd_api_version,
  '--xml', '@INPUT1@',
    '--icd-lib-path', icd_lib_path,
    '--icd-filename', icd_file_name,
  '--out', '@OUTPUT@',
]
if with_platform_windows
  icd_command += '--use-backslash'
endif

terascale_icd = custom_target(
  'terascale_icd',
  input : [vk_icd_gen, vk_api_xml],
  output : 'terascale_icd.@0@.json'.format(host_machine.cpu()),
  command : icd_command,
  build_by_default : true,
  install_dir : with_vulkan_icd_dir,
  install : true,
)

_dev_icdname = 'terascale_devenv_icd.@0@.json'.format(host_machine.cpu())
_dev_icd = custom_target(
  'terascale_devenv_icd',
  input : [vk_icd_gen, vk_api_xml],
  output : _dev_icdname,
  command : [
    prog_python, '@INPUT0@',
    '--api-version', terakan_icd_api_version,
    '--xml', '@INPUT1@',
    '--icd-lib-path', meson.current_build_dir(),
    '--icd-filename', icd_file_name,
    '--out', '@OUTPUT@',
  ],
  build_by_default : true,
)

devenv.append('VK_ICD_FILENAMES', _dev_icd.full_path())

if with_tests
  terakan_carrier_submit_scratch_test = executable(
    'terakan_carrier_submit_scratch_test',
    files('tests/terakan_carrier_submit_scratch_test.c'),
    include_directories : [
      inc_include,
      inc_src,
      include_directories('.'),
    ],
    dependencies : [idep_vulkan_util],
    gnu_symbol_visibility : 'hidden',
  )
  test(
    'terakan-carrier-submit-scratch',
    terakan_carrier_submit_scratch_test,
    suite : ['terakan'],
  )
  test(
    'terakan-carrier-submit-scratch-contract',
    prog_python,
    args : [files('tests/terakan_carrier_submit_scratch_contract_test.py')],
    suite : ['terakan'],
  )
  terakan_wide_phi_selector_test = executable(
    'terakan_wide_phi_selector_test',
    [
      files('tests/terakan_wide_phi_selector_test.c'),
      files('nir/terakan_nir_wide_phi.c'),
    ],
    include_directories : include_directories('.'),
    dependencies : [idep_nir, idep_mesautil],
    gnu_symbol_visibility : 'hidden',
  )
  test(
    'terakan-wide-phi-selector',
    terakan_wide_phi_selector_test,
    suite : ['terakan'],
  )
  terakan_tg4_metadata_test = executable(
    'terakan_tg4_metadata_test',
    files('tests/terakan_tg4_metadata_test.c'),
    include_directories : [
      inc_include,
      inc_src,
      include_directories('.'),
    ],
    gnu_symbol_visibility : 'hidden',
  )
  test(
    'terakan-tg4-metadata',
    terakan_tg4_metadata_test,
    suite : ['terakan'],
  )
  test(
    'terakan-tg4-metadata-contract',
    prog_python,
    args : [files('tests/terakan_tg4_metadata_contract_test.py')],
    suite : ['terakan'],
  )
  terakan_descriptor_set_layout_mask_test = executable(
    'terakan_descriptor_set_layout_mask_test',
    files('tests/terakan_descriptor_set_layout_mask_test.c'),
    include_directories : include_directories('.'),
    gnu_symbol_visibility : 'hidden',
  )
  test(
    'terakan-descriptor-set-layout-mask',
    terakan_descriptor_set_layout_mask_test,
    suite : ['terakan'],
  )
  terakan_draw_indirect_offset_test = executable(
    'terakan_draw_indirect_offset_test',
    files('tests/terakan_draw_indirect_offset_test.c'),
    include_directories : include_directories('.'),
    gnu_symbol_visibility : 'hidden',
  )
  test(
    'terakan-draw-indirect-offset',
    terakan_draw_indirect_offset_test,
    suite : ['terakan'],
  )
  terakan_image_size_resource_test = executable(
    'terakan_image_size_resource_test',
    files('tests/terakan_image_size_resource_test.c'),
    include_directories : [
      inc_include,
      inc_src,
      inc_mesa,
      inc_gallium,
      inc_gallium_aux,
      inc_amd,
      inc_amd_common,
      inc_compiler,
      inc_util,
      include_directories('.'),
    ],
    objects : libvulkan_terascale.extract_all_objects(recursive : false),
    dependencies : libterakan_deps,
    gnu_symbol_visibility : 'hidden',
  )
  test(
    'terakan-image-size-resource',
    terakan_image_size_resource_test,
    suite : ['terakan'],
  )
  terakan_spi_ps_input_test = executable(
    'terakan_spi_ps_input_test',
    files('tests/terakan_spi_ps_input_test.c'),
    include_directories : [
      inc_include,
      inc_src,
      inc_gallium,
      inc_gallium_aux,
      inc_amd_common,
      include_directories('.'),
    ],
    dependencies : [idep_nir_headers, idep_mesautil],
    gnu_symbol_visibility : 'hidden',
  )
  test(
    'terakan-spi-ps-input',
    terakan_spi_ps_input_test,
    suite : ['terakan'],
  )
  terakan_robustness_metadata_test = executable(
    'terakan_robustness_metadata_test',
    files('tests/terakan_robustness_metadata_test.c'),
    include_directories : [
      inc_include,
      inc_src,
      include_directories('.'),
    ],
    gnu_symbol_visibility : 'hidden',
  )
  test(
    'terakan-robustness-metadata',
    terakan_robustness_metadata_test,
    suite : ['terakan'],
  )
  test(
    'terakan-robustness-metadata-contract',
    prog_python,
    args : [files('tests/terakan_robustness_metadata_contract_test.py')],
    suite : ['terakan'],
  )
  test(
    'terakan-multiview-state-contract',
    prog_python,
    args : [files('tests/terakan_multiview_state_contract_test.py')],
    suite : ['terakan'],
  )
  test(
    'terakan-softfp64-lifetime-contract',
    prog_python,
    args : [files('tests/terakan_softfp64_lifetime_contract_test.py')],
    suite : ['terakan'],
  )
  test(
    'terakan-maintenance4-properties-contract',
    prog_python,
    args : [files('tests/terakan_maintenance4_properties_contract_test.py')],
    suite : ['terakan'],
  )
  test(
    'terakan-softfp64-path-contract',
    prog_python,
    args : [files('tests/terakan_softfp64_path_contract_test.py')],
    suite : ['terakan'],
  )
endif
