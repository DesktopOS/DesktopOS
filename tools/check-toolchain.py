#!/usr/bin/env python3
"""Check that a build directory uses the toolchain tools/toolchain.py built, and that it is current.

    tools/check-toolchain.py --toolchain-bin <dir> [--rust] [--go] <tool> [<tool> ...]

Every object the build produces is LLVM bitcode (-flto=thin), so the tools that compile, archive and link it have to
be one code generator, and the runtimes compiled out of external/llvm-project have to be the same revision. Building
the toolchain from that submodule makes them one by construction; this refuses the two ways that can still go wrong:
a tool from somewhere else (a cross file edited to name an installed LLVM), and a toolchain built before the
submodule or toolchain/patches last changed. With --rust, it also refuses rustc and cargo when they are missing or
stale, and the vendored crates the tree's cargo packages use when their locks have changed. With --go, it refuses Go
when it is missing or stale, unless DESKTOP_GO_ROOT names a Go tree to use instead. Prints a summary on success."""

from __future__ import annotations

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import toolchain


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--toolchain-bin", required=True, help="where the build expects the toolchain's tools")
    parser.add_argument("--rust", action="store_true", help="also require current rustc and cargo")
    parser.add_argument("--go", action="store_true", help="also require a current Go")
    parser.add_argument("tools", nargs="+", help="the compiler, archiver and other tools the build directory uses")
    options = parser.parse_args()

    expected = os.path.realpath(options.toolchain_bin)
    if expected != os.path.realpath(toolchain.bin_directory()):
        sys.stderr.write(
            f"check-toolchain: the build expects the toolchain in {options.toolchain_bin}, but\n"
            f"  tools/toolchain.py installs it in {toolchain.bin_directory()}.\n"
        )
        return 1

    reason = toolchain.stale_reason()
    if options.rust:
        reason = reason or toolchain.rust_stale_reason() or toolchain.crates_stale_reason()
    if options.go and not os.environ.get("DESKTOP_GO_ROOT"):
        reason = reason or toolchain.go_stale_reason()
    if reason:
        sys.stderr.write(
            f"check-toolchain: {reason}\n  Build it with:  tools/toolchain.py build\n  and then reconfigure.\n"
        )
        return 1

    for tool in options.tools:
        if os.path.dirname(os.path.realpath(tool)) != expected:
            sys.stderr.write(
                f"check-toolchain: {tool} is not from {options.toolchain_bin}. The build's\n"
                "  objects are bitcode for the toolchain built from external/llvm-project, so\n"
                "  every tool that reads them has to be that toolchain's.\n"
            )
            return 1

    print(toolchain.description())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
