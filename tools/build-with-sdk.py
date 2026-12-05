#!/usr/bin/env python3
"""Builds a Meson project against the SDK, as a project outside this tree would, and copies
named outputs out of it. The tree's in-tree SDK consumer uses this; see library/sdk.md.

Configures with the SDK's cross file the first time, then builds. When the SDK has been exported
again since the project's last build, the build is set up again from nothing: configuring is when
Meson reads the SDK's pkg-config packages, which name each library's dependencies, it caches what
it found across a reconfigure, and nothing in the project's own build tracks them or the base
libraries the driver adds to every link."""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys


def run(command: list[str]) -> None:
    result = subprocess.run(command)
    if result.returncode != 0:
        sys.stderr.write(f"build-with-sdk: command failed ({result.returncode:d}): {' '.join(command)}\n")
        raise SystemExit(result.returncode)


def find(name: str) -> str:
    found = shutil.which(name) or shutil.which(name, path="/opt/homebrew/bin:/usr/local/bin:/usr/bin")
    if not found:
        raise SystemExit(f"build-with-sdk: {name} was not found on PATH")
    return found


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", required=True, help="the SDK directory")
    parser.add_argument("--stamp", required=True, help="the SDK export's stamp")
    parser.add_argument("--source", required=True, help="the project's source directory")
    parser.add_argument("--build", required=True, help="the project's build directory")
    parser.add_argument("outputs", nargs="+", help="BUILT=COPY: a file in the project's build and where to copy it")
    options = parser.parse_args()
    # Files named relative to the repository, as the rest of the system's are (building.md#file-names).
    os.environ["DESKTOP_SOURCE_ROOT"] = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

    meson = find("meson")
    ninja = find("ninja")
    configured = os.path.exists(os.path.join(options.build, "build.ninja"))
    if not configured:
        if os.path.exists(options.build):
            shutil.rmtree(options.build)
        run(
            [
                meson,
                "setup",
                "--cross-file",
                os.path.join(options.sdk, "share", "meson-cross.ini"),
                options.build,
                options.source,
            ]
        )

    # The export this build last used: the stamp's time, recorded beside the build.
    marker = os.path.join(options.build, "sdk-export")
    export = str(os.stat(options.stamp).st_mtime_ns)
    try:
        with open(marker, encoding="utf-8") as handle:
            previous = handle.read()
    except OSError:
        previous = None
    if configured and previous != export:
        run(
            [
                meson,
                "setup",
                "--wipe",
                "--cross-file",
                os.path.join(options.sdk, "share", "meson-cross.ini"),
                options.build,
                options.source,
            ]
        )

    run([ninja, "-C", options.build])
    with open(marker, "w", encoding="utf-8") as handle:
        handle.write(export)

    for pair in options.outputs:
        built, _, copy = pair.partition("=")
        # A fresh time, so the copy is newer than the export that caused this run.
        shutil.copy(os.path.join(options.build, built), copy)
    return 0


if __name__ == "__main__":
    sys.exit(main())
