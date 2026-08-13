#!/usr/bin/env python3
"""Check that everything that touches bitcode here is one LLVM.

Four things meet in this build: the clang named by the cross file compiles,
llvm-ar indexes, Homebrew's ld.lld links, and the sources under
external/llvm-project supply libc++, libc++abi, libunwind and llvm-libc.
Because the build is compiled -flto=thin, every object any of them handles is
LLVM bitcode rather than machine code, so they are not merely cooperating tools
-- they are pieces of one code generator, and the bitcode between them is a
version-bound interface.

Skew there does not fail like a version mismatch usually does. Bitcode carries
no version its reader enforces, so a stale module is read, auto-upgraded as far
as the reader knows how, and only rejected if what it names has changed shape
in the meantime. That is exactly what Apple clang 21 plus Homebrew ld.lld 22
did: fine until a coroutine appeared, at which point llvm.coro.end had gained
an argument and the link failed in the verifier, pointing at a program that
compiled cleanly. Everything else about that pairing worked, which is why it
survived as long as it did.

So the rule enforced here is the major version, which is the granularity at
which intrinsics and bitcode records are allowed to change. Differences below
it are reported but not fatal: Homebrew upgrades llvm and lld as separate
formulae and one can land days before the other.

Prints a one-line summary on success. On failure, says which of the four
disagrees and how to fix it.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys


def version_of(command: list[str], pattern: str) -> str | None:
    """Run a --version command and pull a dotted version out of its output."""
    try:
        result = subprocess.run(command, capture_output=True, text=True, check=True)
    except (OSError, subprocess.CalledProcessError):
        return None
    match = re.search(pattern, result.stdout + result.stderr)
    return match.group(1) if match else None


def source_version(llvm_project: str) -> str | None:
    """Read the version out of llvm-project's LLVMVersion.cmake."""
    path = os.path.join(llvm_project, "cmake", "Modules", "LLVMVersion.cmake")
    try:
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
    except OSError:
        return None
    parts = []
    for field in ("MAJOR", "MINOR", "PATCH"):
        match = re.search(rf"set\(LLVM_VERSION_{field}\s+(\d+)\)", text)
        if not match:
            return None
        parts.append(match.group(1))
    return ".".join(parts)


def major(version: str) -> str:
    return version.split(".")[0]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", required=True, help="the clang the cross file names")
    parser.add_argument("--archiver", required=True, help="the llvm-ar the static libraries use")
    parser.add_argument("--linker", required=True, help="the ld.lld the links use")
    parser.add_argument("--llvm-project", required=True, help="external/llvm-project source root")
    options = parser.parse_args()

    # Apple's clang reports a version of its own ("Apple clang version 21.0.0"),
    # which is not an LLVM release number and is not comparable with the other
    # two. Refuse it by name rather than pretending to compare.
    raw = subprocess.run([options.compiler, "--version"], capture_output=True, text=True).stdout
    if "Apple clang" in raw:
        sys.stderr.write(
            f"check-toolchain: {options.compiler} is Apple clang, whose version number is its own\n"
            f"  and not an LLVM release. The build needs Homebrew's LLVM, which is keg-only:\n"
            f"      brew install llvm\n"
            f"  and then reconfigure, since the cross file names it by full path.\n"
        )
        return 1

    found = {
        "compiler": (options.compiler, version_of([options.compiler, "--version"], r"clang version (\d+\.\d+\.\d+)")),
        "archiver": (options.archiver, version_of([options.archiver, "--version"], r"LLVM version (\d+\.\d+\.\d+)")),
        "linker": (options.linker, version_of([options.linker, "--version"], r"LLD (\d+\.\d+\.\d+)")),
        "sources": (options.llvm_project, source_version(options.llvm_project)),
    }

    for role, (path, version) in found.items():
        if version is None:
            sys.stderr.write(f"check-toolchain: could not read an LLVM version from the {role} at {path}\n")
            return 1

    versions = {role: version for role, (_, version) in found.items()}
    majors = {major(version) for version in versions.values()}

    if len(majors) > 1:
        sys.stderr.write("check-toolchain: these are not all the same LLVM.\n")
        for role, (path, version) in found.items():
            sys.stderr.write(f"  {role:9s} {version:10s} {path}\n")
        sys.stderr.write(
            "\n"
            "  Every object this build produces is LLVM bitcode (-flto=thin), so the\n"
            "  tools that compile, index and link it have to be one code generator,\n"
            "  and the headers compiled out of llvm-project have to match them.\n"
            "\n"
            "      brew upgrade llvm lld\n"
            "      git submodule update --init external/llvm-project\n"
            "\n"
            "  then reconfigure. If the submodule is the odd one out, move it to the\n"
            "  release that matches: git -C external/llvm-project checkout llvmorg-<version>\n"
        )
        return 1

    summary = " ".join(f"{role} {version}" for role, version in versions.items())
    if len(set(versions.values())) > 1:
        print(f"LLVM {major(next(iter(versions.values())))} ({summary}) -- same major, differing point releases")
    else:
        print(f"LLVM {next(iter(versions.values()))} (compiler, archiver, linker and llvm-project)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
