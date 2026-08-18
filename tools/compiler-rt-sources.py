#!/usr/bin/env python3
"""Extracts compiler-rt's builtin source list from its own CMakeLists.

The builtins are the runtime the compiler assumes exists. Clang lowers some operations into calls
rather than instructions -- complex multiplication, 128-bit division, conversions to and from the
x87 80-bit format -- and those calls have to land somewhere. Nothing in this tree provided them
until now, which showed up as __muldc3, __mulsc3 and __mulxc3 undefined in libbase.so.

The list is read out of upstream's build definition for the reason tools/mlibc-sources.py reads
mlibc's: it is long, it changes between releases, and a submodule bump should pick that up rather
than leave a transcribed copy quietly wrong.

One configuration is produced per architecture, from the parts of the CMake that configuration
reaches:

    x86_64   GENERIC_SOURCES + GENERIC_TF_SOURCES + x86_ARCH_SOURCES + the x86_64/ files
    aarch64  GENERIC_SOURCES + GENERIC_TF_SOURCES + the aarch64/ files

An architecture file replaces the generic one of the same name rather than joining it. That is what
upstream's filter_builtin_sources does, and skipping it is a duplicate definition of __fe_getround,
__floatdidf and six others.

This is a parser for the literal `set(NAME ...)` blocks compiler-rt actually uses, not for the CMake
language. A name it cannot resolve is a hard error: guessing would produce a runtime that links and
is missing pieces.
"""

from __future__ import annotations

import argparse
import os
import re
import sys

# Added directly to <arch>_SOURCES rather than through a list, so there is no `set(...)` block to
# read them out of. The x86_64 .S files are inside `if (NOT WIN32)` and the xf ones inside `if (NOT
# ANDROID)`, both of which hold here.
X86_64_SOURCES = [
    "x86_64/floatdidf.c",
    "x86_64/floatdisf.c",
    "x86_64/floatundidf.S",
    "x86_64/floatundisf.S",
    "x86_64/floatdixf.c",
    "x86_64/floatundixf.S",
]

# aarch64_SOURCES is GENERIC_TF_SOURCES + GENERIC_SOURCES + these two, and then a long tail of SME
# and pointer-authentication routines this target does not want:
#
#   cpu_model/aarch64.c reads the CPU feature bits for function multiversioning out of the auxiliary
#   vector, so every branch of it is #if'd on an operating system -- Linux, the BSDs, Windows,
#   Darwin. There is no freestanding branch, and nothing in the kernel resolves an ifunc.
#
#   aarch64/emupac.cpp emulates PAC on cores without it, and is the only C++ file in the builtins.
#   The kernel is not built with -mbranch-protection, so nothing calls it.
#
#   The aarch64/sme-* files are behind COMPILER_RT_HAS_AARCH64_SME, which is a probe of the host
#   compiler rather than a property of the target. SME is not in the -mcpu this build names.
AARCH64_SOURCES = [
    "aarch64/fp_mode.c",
]

# The lists each architecture's build is assembled from, in the order CMakeLists sets them, and the
# files it adds outside a list.
ARCHITECTURES = {
    "x86_64": (
        ["GENERIC_SOURCES", "GENERIC_TF_SOURCES", "x86_ARCH_SOURCES"],
        X86_64_SOURCES,
    ),
    "aarch64": (
        ["GENERIC_SOURCES", "GENERIC_TF_SOURCES"],
        AARCH64_SOURCES,
    ),
}

SET_BLOCK = r"set\(\s*{name}\b(?P<body>.*?)\n\)"
SOURCE = re.compile(r"^\s*([A-Za-z0-9_/\.]+\.(?:c|S))\s*$", re.M)


class ParseError(Exception):
    pass


def block(text: str, name: str) -> str:
    match = re.search(SET_BLOCK.format(name=re.escape(name)), text, re.S)
    if not match:
        raise ParseError(f'CMakeLists.txt has no "set({name} ...)" block')

    return match.group("body")


def sources_in(text: str, name: str) -> list[str]:
    found = SOURCE.findall(block(text, name))
    if not found:
        raise ParseError(f'"set({name} ...)" listed no source files')

    return found


def collect(root: str, cpu: str) -> list[str]:
    path = os.path.join(root, "CMakeLists.txt")
    with open(path) as handle:
        text = handle.read()

    groups, extra = ARCHITECTURES[cpu]

    names: list[str] = []
    for group in groups:
        names += sources_in(text, group)
    names += extra

    # An architecture file wins over the generic file of the same name. Both may be listed --
    # x86_ARCH_SOURCES names i386/fp_mode.c while GENERIC_SOURCES names fp_mode.c -- and taking both
    # is a duplicate symbol at the link rather than anything the compiler complains about.
    #
    # Compared without the extension, because the architecture version is often the assembly one:
    # x86_64/floatundidf.S replaces floatundidf.c.
    def stem(name: str) -> str:
        return os.path.splitext(os.path.basename(name))[0]

    overridden = {stem(name) for name in names if "/" in name}

    ordered: list[str] = []
    seen: set[str] = set()
    for name in names:
        if "/" not in name and stem(name) in overridden:
            continue

        # The same file can appear in two groups; x86_ARCH_SOURCES and x86_80_BIT_SOURCES overlap.
        if name in seen:
            continue

        seen.add(name)
        ordered.append(name)

    missing = [name for name in ordered if not os.path.exists(os.path.join(root, name))]
    if missing:
        raise ParseError("listed but not present: " + ", ".join(sorted(missing)))

    return ordered


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, help="compiler-rt/lib/builtins")
    parser.add_argument("--cpu", required=True, help="the Meson CPU family name")
    args = parser.parse_args()

    if args.cpu not in ARCHITECTURES:
        sys.stderr.write(f"compiler-rt-sources: no source list for {args.cpu}\n")
        return 1

    try:
        for name in collect(args.root, args.cpu):
            print(name)
    except (ParseError, OSError) as error:
        sys.stderr.write(f"compiler-rt-sources: {error}\n")
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
