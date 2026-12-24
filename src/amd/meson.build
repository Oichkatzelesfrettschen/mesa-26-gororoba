# Copyright © 2017 Intel Corporation
# SPDX-License-Identifier: MIT

inc_amd = include_directories('.')

if with_tools.contains('drm-shim')
  subdir('drm-shim')
endif

# Generic Radeon DRM Vulkan transport (GEM/PRIME/CS/completion mechanics
# over radeon_drm.h).  It carries no Gallium dependency, so it builds from
# this early site for any consumer.
if dep_libdrm.found() and (with_ati_r300_vk or with_tests)
  subdir('radeon/drm_vk')
endif

with_amd_rdp = with_amd_vk and amd_options.contains('rdp') and not with_platform_windows
if with_amd_rdp
  # DevDriver Meson subproject for RDP integration - it has to come before 'common'
  dep_devdriver = dependency(
    'devdriver',
    fallback : ['devdriver', 'dep_devdriver'],
    default_options : ['werror=false'],
  )
endif

if with_amd_vk or with_gallium_radeonsi
  subdir('addrlib')
  subdir('common')
  if amd_with_llvm
    subdir('llvm')
  else
    libamd_common_llvm = []
  endif
  subdir('compiler')
endif

if with_amd_vk
  subdir('vulkan')
  if with_aco_tests
    subdir('compiler/tests')
  endif
endif

if with_gallium_radeonsi
  subdir('vpelib')
  subdir('gmlib')
  subdir('lanczoslib')
endif

# Terakan TeraScale Vulkan driver
if with_amd_terascale_vk or with_gallium_r600
  subdir('terascale/common')
  subdir('terascale/compiler')
endif

if with_amd_terascale_vk
  subdir('terascale/vulkan')
endif

# R300 include roots, owned here so the compiler library, the Gallium r300
# driver, and the R3V Vulkan driver all resolve them from one definition.
inc_amd_r300_common = include_directories('r300/common')

# The R300 common object library is built before either API consumer; its
# source census separately holds the three pending P2 ownership moves.
# Its tests remain gated inside the subdirectory, so a production-only build
# still gets the one object owner without registering host proof binaries.
if with_gallium_r300 or with_ati_r300_vk
  subdir('r300/common')

  # The R300 shader compiler is a Gallium/NIR consumer of common contracts;
  # the pure Vulkan lane does not link it.
  subdir('r300/compiler')
endif

# Portable CPU vertex execution for the native R3V lane; host-only, with
# its qualification oracle under with_tests.
if with_ati_r300_vk or (with_tests and with_gallium_r300)
  subdir('r300/cpu')
endif

if with_ati_r300_vk
  subdir('r300/vulkan')
endif
