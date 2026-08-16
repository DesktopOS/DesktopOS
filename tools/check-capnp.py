#!/usr/bin/env python3
"""Check that the host capnp compiler matches the vendored Cap'n Proto runtime.

Two halves have to agree. `capnp compile` runs on the host and comes from
Homebrew; the runtime the code it emits is compiled against comes from
external/capnproto and is cross-compiled here. Generated code is not
self-contained -- it includes upstream's headers and calls into them -- so the
two are one library split across a version boundary nothing else guards.

Skew there is not a link error. Generated code from a newer compiler against an
older runtime compiles as far as the declarations agree and diverges where they
do not, which lands as a wrong field offset or a missing symbol rather than as
"these versions differ".

The runtime's version is read out of capnp/common.h rather than out of git, so
this answers the same way in a checkout and in an exported tree. The rule is
exact equality: unlike LLVM, whose point releases are bitcode-compatible and are
only warned about in tools/check-toolchain.py, capnp's generated code and its
runtime are a single build in upstream's own CMake and are not versioned against
each other at all.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys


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
            f"  Populate the submodule with:  git submodule update --init external/capnproto\n"
        )
        return 1

    host = host_version(options.tool)
    if host is None:
        sys.stderr.write(
            f"check-capnp: no host capnp compiler.\n"
            f"  The schemas under this tree are compiled by a tool that runs on the host:\n"
            f"      brew install capnp\n"
            f"  It has to be {vendored}, matching external/capnproto.\n"
        )
        return 1

    if host != vendored:
        sys.stderr.write(
            f"check-capnp: the host compiler and the vendored runtime are different versions.\n"
            f"  host      {host:8s} {options.tool}\n"
            f"  vendored  {vendored:8s} {options.root}\n"
            f"\n"
            f"  Generated code includes the vendored headers and calls into them, so the two\n"
            f"  are one library. Move whichever is wrong:\n"
            f"      brew upgrade capnp\n"
            f"      git -C external/capnproto checkout v{host}\n"
        )
        return 1

    print(f"Cap'n Proto {vendored} (host compiler and vendored runtime)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
