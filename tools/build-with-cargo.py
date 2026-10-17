#!/usr/bin/env python3
"""Builds a cargo package against the SDK, as a Rust port outside this tree would be built, and
copies named outputs out of it. The tree's Rust SDK fixture uses this; see library/sdk.md.

Runs the toolchain's cargo and rustc (tools/toolchain.py installs both) for the SDK's target
triple, which is the same name in Rust as in clang, with the SDK's desktop-cc as the linker. The
package must build offline from its Cargo.lock. Its target directory is cleaned when the SDK has
been exported again since its last build: cargo tracks its own sources and the compiler, but not
the base libraries every link takes from the SDK."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import toolchain


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, help="the SDK directory")
    parser.add_argument("--stamp", required=True, help="the SDK export's stamp")
    parser.add_argument("--manifest", required=True, help="the package's Cargo.toml")
    parser.add_argument("--build", required=True, help="the package's target directory")
    parser.add_argument("outputs", nargs="+", help="BUILT=COPY: a file the release build makes and where to copy it")
    options = parser.parse_args()

    reason = toolchain.rust_stale_reason()
    if reason:
        sys.stderr.write(f"build-with-cargo: {reason}\n  Build it with:  tools/toolchain.py build\n")
        return 1

    with open(os.path.join(options.sdk, "share", "desktop-sdk.json"), encoding="utf-8") as handle:
        triple = json.load(handle)["triple"]

    # The export this build last used: the stamp's time, recorded beside the build.
    marker = os.path.join(options.build, "sdk-export")
    export = str(os.stat(options.stamp).st_mtime_ns)
    try:
        with open(marker, encoding="utf-8") as handle:
            previous = handle.read()
    except OSError:
        previous = None
    if previous != export and os.path.exists(options.build):
        shutil.rmtree(options.build)
    os.makedirs(options.build, exist_ok=True)

    tools = toolchain.bin_directory()
    variable = triple.upper().replace("-", "_")
    environment = {
        **os.environ,
        "RUSTC": os.path.join(tools, "rustc"),
        f"CARGO_TARGET_{variable}_LINKER": os.path.join(options.sdk, "bin", "desktop-cc"),
        # Nothing from the person's own cargo configuration or registry cache.
        "CARGO_HOME": os.path.join(options.build, "cargo-home"),
    }
    for name in ("RUSTFLAGS", "CARGO_ENCODED_RUSTFLAGS", "CARGO_BUILD_TARGET"):
        environment.pop(name, None)

    command = [
        os.path.join(tools, "cargo"),
        "build",
        "--release",
        "--locked",
        "--offline",
        "--quiet",
        "--target",
        triple,
        "--manifest-path",
        options.manifest,
        "--target-dir",
        options.build,
    ]
    result = subprocess.run(command, env=environment)
    if result.returncode != 0:
        sys.stderr.write(f"build-with-cargo: cargo failed ({result.returncode:d}): {' '.join(command)}\n")
        return result.returncode

    with open(marker, "w", encoding="utf-8") as handle:
        handle.write(export)

    release = os.path.join(options.build, triple, "release")
    for pair in options.outputs:
        built, _, copy = pair.partition("=")
        # A fresh time, so the copy is newer than the export that caused this run.
        shutil.copy(os.path.join(release, built), copy)
    return 0


if __name__ == "__main__":
    sys.exit(main())
