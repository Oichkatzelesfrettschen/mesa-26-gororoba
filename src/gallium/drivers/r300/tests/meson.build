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
