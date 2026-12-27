# r300 full profile option boundary

The active full r300 profiles are:

- `4_r300_full_release_x86_64v1-clang22-distcc-cache`
- `3_r300_full_debug_optimized_x86_64v1-clang22-distcc-cache`

Both profiles build the same core API surface:

- Gallium driver: `r300`
- Vulkan driver: `ati_r300`
- OpenGL: desktop GL, GLES1, GLES2
- Window systems and loader surfaces: GLVND, GLX DRI, EGL, GBM
- Platforms: X11, Wayland, surfaceless, DRM, XCB
- Video and presentation: r300 Gallium-VA MPEG-1/MPEG-2 decode and the restored
  Gallium-XA 2D/Xv frontend
- Tooling: r300 tools, shader cache, Gallium HUD/lm-sensors

Both profiles keep software rasterizers and non-r300 hardware drivers out:

- no `swrast`, `llvmpipe`, `softpipe`, r600, radeonsi, or terakan
- no Rusticl, D3D10 UMD, MediaFoundation, or unrelated video codecs

LLVM compiles the vertex shaders of the release profile only:

- release config: `llvm = 'enabled'`, `draw-use-llvm = true`
- debug configs: `llvm = 'disabled'`, `draw-use-llvm = false`

Zink is a deliberate debug-profile exception, not a shared exclusion:

- debug config: `gallium-drivers = ['r300', 'zink']` so zink can ride the
  `ati_r300` ICD as the zink-upon-r3v GL-on-Vulkan experiment lane
- release config: `gallium-drivers = ['r300']` with no zink

The release profile uses `buildtype = 'release'`, `b_ndebug = 'true'`, `-O2`,
and `build-tests = true` for the Vostro runtime lane.  The canonical
`rebuild-4_r300_full_release_x86_64v1-clang22-distcc-cache` target configures and
builds this profile, then runs the registered in-tree unit tests through the
locked release `make test` target.  Rerun those tests without rebuilding with
the same release selectors:

```sh
make -C build-infra test \
  PROFILE=4_r300_full_release_x86_64v1-clang22-distcc-cache \
  HOSTENV=vostro1000-x86-64-v1-clang22-ccache-distcc \
  COMPILER_CHAIN=ccache \
  PREFIX="$MESA_BUILD_ROOT/prefix"
```

Those results are build/test evidence and do not establish hardware behavior
or CTS/Piglit/dEQP conformance.

The debug profile uses `buildtype = 'debugoptimized'`, `b_ndebug = 'false'`, and
the same x86-64-v1 ISA/linker policy with frame pointers for RCA.  It also sets
`build-tests = true`; debug-only instrumentation and tooling include Valgrind
annotations, libunwind, Perfetto CPU-side timeline hooks, standalone compiler
tools, and the mesa overlay/device-select Vulkan layers.  The release profile
keeps those debug-only surfaces out of the artifact.

RS485M (PCI `1002:5974`, subsystem `1028:022a`) has no vertex unit:
`r300_parse_chipset()` in `src/amd/r300/common/r300_chipset.c` leaves `has_tcl`
false for it, so the Gallium draw module runs every vertex shader on the CPU.
The release profile compiles them with LLVM.  One glmark2 run per setting on
that part gave these frame rates with LLVM and with `DRAW_USE_LLVM=0` on the
same build: build 126 and 21, bump 38 and 4, shadow 60 and 15, refract 9 and 2.
Scenes bound by fragments stay equal (effect2d 30 and 30, desktop 31 and 32).
The raw output is in `steinmarder-r300`, bundle
`src/re/r300/results/cachyos_vostro1000_rs482_glmark2_live_20260608T175236Z/`.

The package sets no `DRAW_USE_LLVM` in its session files, so the build option
decides.  Set `DRAW_USE_LLVM=0` for a measurement of the C interpreter, and
name the setting beside each vertex result.  The debug profiles keep LLVM out, so gdb and
valgrind see the interpreter.

`egl-native-platform = 'surfaceless'` makes `EGL_DEFAULT_DISPLAY` use the
surfaceless platform, the renderD128 headless path the Piglit/dEQP lane runs
on; X11 and Wayland callers select their platform explicitly. Upstream Mesa
commit b0050c4e754 ("meson: drop misleading `-D egl-native-platform` values")
removed `'drm'`, `'wayland'`, `'windows'`, and `'macos'` from this option's
choices, keeping only the values EGL_DEFAULT_DISPLAY can actually honor.

## The two profiles are the whole r300 lane

The debug profile
`3_r300_full_debug_optimized_*`
(`build-infra/configs/`)
and the release profile
`4_r300_full_release_*`
(`build-infra/configs/alternates/`)
are the canonical r300 pair.
`build-infra/configs/alternates/` also carries the asan `1_` and -O0 `2_`
debug *variants* of the same r300 surface; they are not the primary pair.
The primary pair remains release `4_` and assertions-live debug `3_`.

Every prior r300/vostro variant is removed and subsumed: the GL-only
`r300-canonical-vostro-*`, the Vulkan-ICD-only `r3v-vostro-*` (`opengl=false`),
the `*-vostro-k8-*` Turion-native pair, and the
`r300-{trace,egl-gbm-trace}-vostro-k8` capture variants.  One artifact now
carries the full GL/GLES surface and the ati_r300 ICD, so r300 conformance,
desktop, r3v RCA, and silicon evidence all build from the same standardized
pair: release `4_`, assertions-live debug `3_`.  The x86-64-v1 psABI baseline is
a safe subset of the Turion 64 X2, so the removed k8-native lane added no reach
the generic baseline lacks on this hardware.

## Build placement and artifact hygiene

Qualification uses separate build roots with one profile build directory and
`BUILD_ROOT/prefix` staging directory per root. The default local build root is
the checkout's ignored `build/` directory. External source/control qualification
uses the validated namespace rules in `build-infra/README.md`.

The release, debugoptimized, and ordinary O0 system packages replace one `/usr`
Mesa payload through pacman. The shared stock overlay adds zink and both implicit
Vulkan layers to the release package while retaining release optimization,
assertion, codec, and LLVM settings. Every system variant runs registered tests.
ASan stays in build-owned experimental staging with its scoped runtime launcher.
Package metadata never redirects consumers to an alternate installed prefix.

Concurrent builds serialize through a lock: the Makefile wraps `ninja` in
`flock -x -w 7200 $(HOME)/.cache/mesa-26-gororoba/mesa-build.lock`, so a second
`make build` waits (up to two hours) for an in-flight build instead of
colliding on the cache.  Check whether a build is active with
`flock -n -x ~/.cache/mesa-26-gororoba/mesa-build.lock true && echo free || echo busy`.

`.gitignore` guards the in-tree artifacts a hand-run build can drop: `/build`
and the documented `/builddir`/`/builddir-*` Meson directories, the clangd
`compile_commands.json` database, the GNU-global/clangd index files
(`GTAGS`/`tags`/etc.), and `build-infra/shadercache.bin`.

## Historical options

Older Mesa branches exposed additional Gallium frontends.  `gallium-xa` has
since been restored in this fork for the r300 lane; the remaining rows are still
branch-archeology items, not missing toggles in the current profile.

| option | present in old release option files | current status |
|---|---|---|
| `gallium-nine` | Mesa 22.3, 23.3, 24.3 | absent by Mesa 25.3 and current Mesa 26 |
| `gallium-xa` | Mesa 22.3, 23.3, 24.3 | restored in this fork for r300 2D/Xv |
| `gallium-vdpau` | Mesa 22.3, 23.3, 24.3 | absent by Mesa 25.3 and current Mesa 26 |
| `gallium-omx` | Mesa 22.3, 23.3 | absent by Mesa 24.3, 25.3, and current Mesa 26 |

Restoring any remaining frontend means carrying old state trackers forward as
source code, not adding Meson options to this build profile.

`osmesa` still exists in older releases, but this r300 profile does not enable
it because the lane is intentionally no-swrast/no-llvmpipe.  If a future
hardware-backed offscreen OSMesa experiment is needed, it should be a separate
profile and evidence lane.
