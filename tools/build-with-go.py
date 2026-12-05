#!/usr/bin/env python3
"""Builds a Go module against the SDK, as a Go port outside this tree would be built, and writes the program to an
output path, and with --no-cgo-output, a build without cgo to another. The tree's Go SDK fixture uses this; see
library/sdk.md#go.

Builds with the SDK's desktop-go, offline, with a build cache and module cache of its own beside the build. The cache
is cleaned when the SDK has been exported again or Go rebuilt since the last build: Go tracks its own sources and the
toolchain, but not the base libraries every link takes from the SDK."""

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
    parser.add_argument("--module", required=True, help="the module's directory")
    parser.add_argument("--build", required=True, help="a directory for the build's caches")
    parser.add_argument("--output", required=True, help="where to write the program, built with desktop-go's defaults")
    parser.add_argument("--no-cgo-output", help="where to write the program built without cgo")
    options = parser.parse_args()

    if not os.environ.get("DESKTOP_GO_ROOT"):
        reason = toolchain.go_stale_reason()
        if reason:
            sys.stderr.write(f"build-with-go: {reason}\n  Build it with:  tools/toolchain.py go\n")
            return 1

    marker = os.path.join(options.build, "sdk-export")
    export = str(os.stat(options.stamp).st_mtime_ns) + "\n" + json.dumps(toolchain.go_identity(), sort_keys=True)
    try:
        with open(marker, encoding="utf-8") as handle:
            previous = handle.read()
    except OSError:
        previous = None
    if previous != export and os.path.exists(options.build):
        shutil.rmtree(options.build)
    os.makedirs(options.build, exist_ok=True)

    # Nothing from the person's own Go configuration, caches or network.
    environment = {
        name: value for name, value in os.environ.items() if not name.startswith("GO") or name == "DESKTOP_GO_ROOT"
    }
    environment.update(
        GOCACHE=os.path.join(os.path.abspath(options.build), "cache"),
        GOPATH=os.path.join(os.path.abspath(options.build), "path"),
        GOENV="off",
        GOPROXY="off",
        GOFLAGS="-mod=mod",
        # cgo's files named relative to the repository, as the rest of the system's are (building.md#file-names).
        DESKTOP_SOURCE_ROOT=os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    )
    # go builds in the module's directory, so every path it is given is absolute.
    builds = [(options.output, {})]
    if options.no_cgo_output:
        builds.append((options.no_cgo_output, {"CGO_ENABLED": "0"}))
    for output, settings in builds:
        command = [
            os.path.join(os.path.abspath(options.sdk), "bin", "desktop-go"),
            "build",
            "-trimpath",
            "-o",
            os.path.abspath(output),
            ".",
        ]
        if subprocess.run(command, cwd=options.module, env=dict(environment, **settings)).returncode != 0:
            return 1

    with open(marker, "w", encoding="utf-8") as handle:
        handle.write(export)
    return 0


if __name__ == "__main__":
    sys.exit(main())
