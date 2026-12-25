#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare the GL surface r300 advertises with a checked-in expectation.

The probe runs on the radeon no-op DRM shim, once for desktop GL and once for
GLES.  Each run yields the API version, the shading language version, and the
extension list, so a version gate that changes alone shows up as a difference.
Run with --update to write the expectation from the current driver.
"""

import argparse
import difflib
import os
import pathlib
import re
import subprocess
import sys
import tempfile


def probe(args, api, home):
    # The environment is built from scratch: driver options, overrides, and
    # driconf files of the host would change the advertised surface.
    env = {
        "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        "HOME": home,
        "XDG_CACHE_HOME": home,
        "XDG_CONFIG_HOME": home,
        "DRIRC_CONFIGDIR": home,
        "MESA_SHADER_CACHE_DISABLE": "true",
        "MESA_LOADER_DRIVER_OVERRIDE": "r300",
        "LD_LIBRARY_PATH": os.pathsep.join(args.library_dir),
        "LD_PRELOAD": args.shim,
        "RADEON_GPU_ID": args.chip,
    }
    if args.egl_vendor_json:
        env["__EGL_VENDOR_LIBRARY_FILENAMES"] = args.egl_vendor_json
    run = subprocess.run([args.probe, api], env=env, capture_output=True,
                         text=True, check=False)
    if run.returncode != 0:
        sys.exit(f"{api} probe exits {run.returncode}:\n{run.stderr}")
    return dict(line.split(" ", 1) for line in run.stdout.splitlines())


def version(text):
    """Keep the API and number; drop the Mesa release and commit."""
    match = re.match(r"((?:OpenGL ES (?:GLSL ES )?)?\d+\.\d+)", text)
    if not match:
        sys.exit(f"unrecognized version string: {text!r}")
    return match.group(1)


def surface(args):
    lines = []
    with tempfile.TemporaryDirectory() as home:
        for api in ("gl", "es"):
            fields = probe(args, api, home)
            if args.renderer not in fields["renderer"]:
                sys.exit(f"{api} renderer is {fields['renderer']!r}, "
                         f"expected {args.renderer!r}")
            lines.append(f"{api} version {version(fields['version'])}")
            lines.append(f"{api} glsl {version(fields['glsl'])}")
            lines += [f"{api} extension {name}"
                      for name in sorted(fields["extensions"].split())]
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", required=True)
    parser.add_argument("--shim", required=True)
    parser.add_argument("--library-dir", action="append", required=True)
    parser.add_argument("--egl-vendor-json")
    parser.add_argument("--chip", required=True)
    parser.add_argument("--renderer", required=True)
    parser.add_argument("--expected", required=True, type=pathlib.Path)
    parser.add_argument("--update", action="store_true")
    args = parser.parse_args()

    actual = surface(args)
    if args.update:
        args.expected.write_text("\n".join(actual) + "\n", encoding="utf-8")
        return 0

    expected = args.expected.read_text(encoding="utf-8").splitlines()
    if actual == expected:
        print(f"{args.renderer}: {len(actual)} lines match")
        return 0
    print("\n".join(difflib.unified_diff(
        expected, actual, "expected", "advertised", lineterm="", n=0)))
    return 1


if __name__ == "__main__":
    sys.exit(main())
