#!/usr/bin/env python3
"""Extracts mlibc's source lists from its own meson.build files.

mlibc is built from this tree's Meson rather than its own, for the reasons in the mlibc section of
external/meson.build. Its source lists are four hundred files long and grow with every release, so
they are read out of upstream's build definition here instead of being transcribed. A submodule bump
then picks up added and removed files by itself, and a file that moves produces a "no such file"
from Meson rather than being silently dropped.

This is deliberately a parser for the handful of literal `files(...)` and `static_library(...)`
statements mlibc actually uses, not for the Meson language. Anything it does not recognise is a hard
error: guessing would produce a libc that links and is missing pieces.

Groups, matching the flag groups they are compiled with:

  rtld    The static dynamic linker, which mlibc compiles with -DMLIBC_BUILDING_RTLD.
  libc    Everything else in the C library proper -- C++, and the bulk of it.
  math    musl's generic math routines, which are C and come from ansi/musl-generic-math.
  regex   musl's regex routines, which are C and come from posix/musl-generic-regex.
"""

import argparse
import pathlib
import re
import sys

# Every source path mlibc names is a plain single quoted string, except for the few that splice the
# CPU family in with Meson's path operator. Both forms are matched here and nothing else is.
QUOTED = re.compile(r"'([^']+)'")
CPU_SPLICE = re.compile(r"'([^']+)'\s*/\s*host_machine\.cpu_family\(\)\s*/\s*'([^']+)'")


def block_after(text, opener, path):
    """The text between `opener`'s opening bracket and the matching close.

    `opener` may end at the bracket, as `files(` does, or part way into the argument list, as
    `static_library('mlibc-musl-math'` does. Either way the scan starts at the first bracket in it,
    so that the nesting count begins at the right depth.
    """
    start = text.find(opener)
    if start < 0:
        raise SystemExit(f"{path}: expected to find {opener!r}")

    # Lists open with a square bracket and calls with a round one; both nest the same way.
    bracket = min(
        (
            text.find(kind, start, start + len(opener))
            for kind in "(["
            if text.find(kind, start, start + len(opener)) >= 0
        ),
        default=-1,
    )

    if bracket < 0:
        raise SystemExit(f"{path}: no bracket in {opener!r}")

    depth = 0
    for index in range(bracket, len(text)):
        if text[index] in "([":
            depth += 1
        elif text[index] in ")]":
            depth -= 1
            if depth == 0:
                return text[bracket + 1 : index]

    raise SystemExit(f"{path}: unterminated {opener!r}")


def sources_in(block, cpu, prefix="", suffixes=(".cpp", ".c", ".S")):
    """The source paths in one `files(...)` or `static_library(...)` argument list."""
    result = []

    # The spliced form has to be consumed first, or the plain matcher would see its two halves as
    # two separate paths.
    for head, tail in CPU_SPLICE.findall(block):
        result.append(f"{head}/{cpu}/{tail}")

    block = CPU_SPLICE.sub("", block)

    for value in QUOTED.findall(block):
        if value.endswith(suffixes):
            result.append(prefix + value if prefix else value)

    return result


def read(root, relative):
    path = root / relative
    if not path.is_file():
        raise SystemExit(f"{path}: not found -- is the mlibc submodule checked out?")

    return path.read_text(), path


def collect(root, group, cpu):
    top, top_path = read(root, "meson.build")

    if group == "rtld":
        return sources_in(block_after(top, "rtld_sources += [", top_path), cpu)

    if group == "math":
        ansi, ansi_path = read(root, "options/ansi/meson.build")
        block = block_after(ansi, "static_library('mlibc-musl-math'", ansi_path)
        return sources_in(block, cpu, prefix="options/ansi/", suffixes=(".c",))

    if group == "regex":
        posix, posix_path = read(root, "options/posix/meson.build")
        block = block_after(posix, "static_library('musl-generic-regex'", posix_path)
        return sources_in(block, cpu, prefix="options/posix/", suffixes=(".c",))

    if group != "libc":
        raise SystemExit(f"unknown group {group!r}")

    result = sources_in(block_after(top, "internal_sources = [", top_path), cpu)

    ansi, ansi_path = read(root, "options/ansi/meson.build")
    result += sources_in(block_after(ansi, "ansi_sources = files(", ansi_path), cpu, prefix="options/ansi/")

    # The per architecture directory each option may add. mlibc reaches these with
    # `subdir(host_machine.cpu_family())`, guarded by whether the directory exists.
    for option in ("ansi", "posix", "internal", "lsb", "elf"):
        relative = f"options/{option}/{cpu}/meson.build"
        if not (root / relative).is_file():
            continue

        text, path = read(root, relative)
        for assignment in ("ansi_sources += files(", "libc_sources += files("):
            if assignment in text:
                result += sources_in(block_after(text, assignment, path), cpu, prefix=f"options/{option}/{cpu}/")

    for option in ("posix", "elf"):
        text, path = read(root, f"options/{option}/meson.build")
        result += sources_in(block_after(text, "libc_sources += files(", path), cpu, prefix=f"options/{option}/")

    lsb, lsb_path = read(root, "options/lsb/meson.build")
    result += sources_in(block_after(lsb, "lsb_sources = files(", lsb_path), cpu, prefix="options/lsb/")

    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, help="the mlibc source tree")
    parser.add_argument("--group", required=True, choices=("libc", "rtld", "math", "regex"))
    parser.add_argument("--cpu", required=True, help="the Meson CPU family name, e.g. x86_64")
    arguments = parser.parse_args()

    sources = collect(pathlib.Path(arguments.root), arguments.group, arguments.cpu)
    if not sources:
        raise SystemExit(f"no sources found for group {arguments.group!r}")

    # One per line, which is what Meson's split('\n') on the captured output wants.
    sys.stdout.write("\n".join(sources))


if __name__ == "__main__":
    main()
