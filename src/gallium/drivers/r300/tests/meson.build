# SPDX-License-Identifier: MIT

# GL surface oracle for r300 on the radeon no-op DRM shim.  It needs libEGL and
# the Gallium DRI library, so src/meson.build enters this directory after both
# exist; the other r300 tests stay in the driver's own meson.build.
r300_gl_version_probe = executable(
  'r300_gl_version_probe',
  'r300_gl_version_probe.c',
  include_directories : [inc_include],
  dependencies : [dep_dl],
  gnu_symbol_visibility : 'hidden',
)

r300_gl_version_args = [
  files('r300_gl_version_check.py'),
  '--probe', r300_gl_version_probe,
  '--shim', libradeon_noop_drm_shim.full_path(),
  '--library-dir', meson.project_build_root() / 'src' / 'egl',
  '--library-dir', meson.project_build_root() / 'src' / 'gallium' / 'targets' / 'dri',
]
if with_glvnd
  r300_gl_version_args += [
    '--egl-vendor-json', devenv_glvnd_egl_json_file.full_path(),
  ]
endif

# One software-TCL R300-class part and one R500-class part: the two families take
# different values for several capabilities.
foreach chip : [
  ['rs485m', '0x5974', 'ATI RS480'],
  ['rv515', '0x7140', 'ATI RV515'],
]
  test(
    'r300-gl-version-@0@'.format(chip[0]),
    prog_python,
    args : r300_gl_version_args + [
      '--chip', chip[1],
      '--renderer', chip[2],
      '--expected', files('r300_gl_version_@0@.txt'.format(chip[0])),
    ],
    depends : [libegl, libgallium_dri, libradeon_noop_drm_shim],
    suite : ['r300'],
  )
endforeach

# The shim lets the test advance the reset counter and refuse submissions.
r300_reset_status_test = executable(
  'r300_reset_status_test',
  'r300_reset_status_test.c',
  include_directories : [inc_include],
  dependencies : [dep_dl],
  gnu_symbol_visibility : 'hidden',
)

r300_shim_env = {
  'LD_PRELOAD' : libradeon_noop_drm_shim.full_path(),
  'LD_LIBRARY_PATH' : ':'.join([
    meson.project_build_root() / 'src' / 'egl',
    meson.project_build_root() / 'src' / 'gallium' / 'targets' / 'dri',
  ]),
  'MESA_LOADER_DRIVER_OVERRIDE' : 'r300',
  'MESA_SHADER_CACHE_DISABLE' : 'true',
}
if with_glvnd
  r300_shim_env += {
    '__EGL_VENDOR_LIBRARY_FILENAMES' : devenv_glvnd_egl_json_file.full_path(),
  }
endif

test(
  'r300-reset-status',
  r300_reset_status_test,
  env : r300_shim_env + {'RADEON_GPU_ID' : '0x5974'},
  depends : [libegl, libgallium_dri, libradeon_noop_drm_shim],
  suite : ['r300'],
)

# The shim hands each submitted command buffer to the test.
r300_command_stream_test = executable(
  'r300_command_stream_test',
  'r300_command_stream_test.c',
  include_directories : [inc_include, include_directories('../../../../amd/r300/common')],
  dependencies : [dep_dl, dep_m, idep_mesautil],
  gnu_symbol_visibility : 'hidden',
)

foreach chip : [
  ['rs485m', '0x5974', 'swtcl'],
  ['rv350', '0x4150', 'tcl'],
]
  test(
    'r300-command-stream-@0@'.format(chip[0]),
    r300_command_stream_test,
    args : [chip[2]],
    env : r300_shim_env + {'RADEON_GPU_ID' : chip[1]},
    depends : [libegl, libgallium_dri, libradeon_noop_drm_shim],
    suite : ['r300'],
  )

  # r300 does not advertise full NPOT textures, so the override admits their
  # mipmaps. The second run shows what the same calls do without the option.
  foreach option : [['on', 'npotmip'], ['off', '']]
    test(
      'r300-npot-mipmap-@0@-@1@'.format(option[0], chip[0]),
      r300_command_stream_test,
      args : [chip[2], 'npot'],
      env : r300_shim_env + {
        'RADEON_GPU_ID' : chip[1],
        'RADEON_DEBUG' : option[1],
        'MESA_EXTENSION_OVERRIDE' : '+GL_ARB_texture_non_power_of_two',
      },
      depends : [libegl, libgallium_dri, libradeon_noop_drm_shim],
      suite : ['r300'],
    )
  endforeach
endforeach
