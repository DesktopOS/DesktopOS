#!/usr/bin/env python3
"""Require the host capnp compiler and vendored runtime to have identical versions.
Read the runtime version from capnp/common.h, including in exported source trees."""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys

import hosttools


def vendored_version(root: str) -> str | None:
    """The version of the runtime under external/capnproto."""
    path = os.path.join(root, "c++", "src", "capnp", "common.h")
    try:
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
    except OSError:
        return None

    parts = []
    for field in ("MAJOR", "MINOR", "MICRO"):
        match = re.search(rf"#define CAPNP_VERSION_{field}\s+(\d+)", text)
        if not match:
            return None
        parts.append(match.group(1))

    return ".".join(parts)


def host_version(tool: str) -> str | None:
    """The version the host compiler reports."""
    try:
        result = subprocess.run([tool, "--version"], capture_output=True, text=True, check=True)
    except (OSError, subprocess.CalledProcessError):
        return None

    match = re.search(r"(\d+\.\d+(?:\.\d+)?)", result.stdout + result.stderr)
    if not match:
        return None

    # capnp reports "0.11" and "1.5" without a micro; the header always has three parts.
    version = match.group(1)
    return version if version.count(".") == 2 else version + ".0"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tool", required=True, help="the host capnp compiler")
    parser.add_argument("--root", required=True, help="the capnproto submodule")
    options = parser.parse_args()

    vendored = vendored_version(options.root)
    if vendored is None:
        sys.stderr.write(
            f"check-capnp: could not read a version from {options.root}\n"
            f"  Populate the submodule with:  git submodule update --init --depth 1 external/capnproto\n"
        )
        return 1

    host = host_version(options.tool)
    if host is None:
        sys.stderr.write(
            f"check-capnp: no host capnp compiler.\n"
            f"  The schemas under this tree are compiled by a tool that runs on the host:\n"
            f"      tools/toolchain.py capnp\n"
            f"  builds it, or {hosttools.install('capnp', 'capnproto')} if that installs\n"
            f"  {vendored}, the version of external/capnproto.\n"
        )
        return 1

    if host != vendored:
        sys.stderr.write(
            f"check-capnp: the host compiler and the vendored runtime are different versions.\n"
            f"  host      {host:8s} {options.tool}\n"
            f"  vendored  {vendored:8s} {options.root}\n"
            f"\n"
            f"  Generated code includes the vendored headers and calls into them, so the two\n"
            f"  are one library. Build the tree's own compiler:\n"
            f"      tools/toolchain.py capnp\n"
            f"  or move whichever is wrong, the installed package or the submodule:\n"
            f"      git -C external/capnproto fetch --depth 1 origin tag v{host}\n"
            f"      git -C external/capnproto checkout v{host}\n"
        )
        return 1

    print(f"Cap'n Proto {vendored} (host compiler and vendored runtime)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
