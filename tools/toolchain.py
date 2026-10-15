#!/usr/bin/env python3
"""Build the compiler, linker and binary tools the system is built with, from external/llvm-project.

    tools/toolchain.py build              configure and build what is out of date, then install it
    tools/toolchain.py build --jobs 6     the same with fewer compile jobs
    tools/toolchain.py check              exit non-zero, saying why, if the installed toolchain is stale
    tools/toolchain.py bin                print the directory the tools are installed in

The toolchain is clang, lld and the LLVM binary tools, built from the same llvm-project revision as the runtimes
(libc++, libc++abi, libunwind, compiler-rt, llvm-libc) with the patches in toolchain/patches applied. Building from
the submodule rather than taking an installed LLVM means the compiler and the runtimes are one revision, the version
changes only when the submodule does, and the compiler can carry the DesktopOS target. See toolchain/README.md.

The patches are applied in a sparse git worktree of the submodule, build-toolchain/src, so the submodule itself stays
the upstream revision. The worktree is reset and the patches applied again only when the revision or a patch changes;
doing it on every build would touch the patched files and rebuild everything that includes them.

The installed toolchain records what it was built from in build-toolchain/install/toolchain.json. `check` compares
that with the submodule, the patches and this script's configuration, which is how a Meson configure (through
tools/check-toolchain.py) refuses a toolchain left behind by a submodule bump."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LLVM_PROJECT = os.path.join(ROOT, "external", "llvm-project")
PATCHES = os.path.join(ROOT, "toolchain", "patches")
WORK = os.path.join(ROOT, "build-toolchain")
SOURCE = os.path.join(WORK, "src")
BUILD = os.path.join(WORK, "llvm")
INSTALL = os.path.join(WORK, "install")
SOURCE_STAMP = os.path.join(WORK, "source.json")
INSTALL_STAMP = os.path.join(INSTALL, "toolchain.json")

# What the worktree checks out: the three projects built, LLVM's shared CMake modules, the third-party code LLVM's
# support library compiles in, and llvm-libc, whose shared utilities it also uses. Tests and unit tests are left out;
# nothing configured here builds them.
SPARSE_PATTERNS = [
    "/cmake/",
    "/third-party/",
    "/libc/",
    "!/libc/test/",
    "/llvm/",
    "!/llvm/test/",
    "!/llvm/unittests/",
    "/clang/",
    "!/clang/test/",
    "!/clang/unittests/",
    "/lld/",
    "!/lld/test/",
    "!/lld/unittests/",
]

# What is installed. clang is also clang++ and lld is also ld.lld and lld-link; the LLVM tools are the binutils the
# build uses (llvm-strip and llvm-objcopy are one program, as are llvm-readelf and llvm-readobj, and llvm-addr2line
# and llvm-symbolizer). clang-format is here so formatting does not depend on which LLVM the host has.
COMPONENTS = [
    "clang",
    "clang-resource-headers",
    "clang-format",
    "lld",
    "llvm-ar",
    "llvm-ranlib",
    "llvm-objcopy",
    "llvm-strip",
    "llvm-nm",
    "llvm-readobj",
    "llvm-readelf",
    "llvm-objdump",
    "llvm-symbolizer",
    "llvm-addr2line",
    "llvm-dwarfdump",
    "llvm-size",
    "llvm-cxxfilt",
]

# The configuration. Both system targets, nothing the build does not use (tests, docs, bindings, the static analyzer),
# and no optional host libraries but the system's zlib, so the tools depend on nothing a package manager installed.
CMAKE_DEFINITIONS = {
    "CMAKE_BUILD_TYPE": "Release",
    "LLVM_ENABLE_PROJECTS": "clang;lld",
    "LLVM_TARGETS_TO_BUILD": "X86;AArch64",
    "LLVM_ENABLE_ASSERTIONS": "OFF",
    "LLVM_INCLUDE_TESTS": "OFF",
    "LLVM_INCLUDE_BENCHMARKS": "OFF",
    "LLVM_INCLUDE_EXAMPLES": "OFF",
    "LLVM_INCLUDE_DOCS": "OFF",
    "LLVM_ENABLE_BINDINGS": "OFF",
    "CLANG_INCLUDE_TESTS": "OFF",
    "CLANG_INCLUDE_DOCS": "OFF",
    "CLANG_ENABLE_STATIC_ANALYZER": "OFF",
    "CLANG_ENABLE_ARCMT": "OFF",
    "LLVM_ENABLE_ZLIB": "ON",
    "LLVM_ENABLE_ZSTD": "OFF",
    "LLVM_ENABLE_LIBXML2": "OFF",
    "LLVM_ENABLE_LIBEDIT": "OFF",
    "LLVM_ENABLE_LIBPFM": "OFF",
    # Off, so the aliases (llvm-readelf, llvm-addr2line) have install targets; the components limit what installs.
    "LLVM_INSTALL_TOOLCHAIN_ONLY": "OFF",
    "LLVM_DISTRIBUTION_COMPONENTS": ";".join(COMPONENTS),
    # Linking clang takes several GiB; more than two at once exhausts a 16 GiB machine.
    "LLVM_PARALLEL_LINK_JOBS": "2",
}


def run(command: list[str], **options) -> subprocess.CompletedProcess:
    return subprocess.run(command, check=True, **options)


def git_output(*arguments: str, cwd: str = LLVM_PROJECT) -> str:
    return subprocess.run(["git", *arguments], cwd=cwd, check=True, capture_output=True, text=True).stdout.strip()


def patch_files() -> list[str]:
    if not os.path.isdir(PATCHES):
        return []
    return sorted(os.path.join(PATCHES, name) for name in os.listdir(PATCHES) if name.endswith(".patch"))


def source_identity() -> dict[str, str]:
    """The submodule revision and the patches applied to it: what the source tree has to be rebuilt from."""
    digest = hashlib.sha256()
    for path in patch_files():
        digest.update(os.path.basename(path).encode() + b"\0")
        with open(path, "rb") as patch:
            digest.update(patch.read())
        digest.update(b"\0")
    return {
        "llvm-project": git_output("rev-parse", "HEAD"),
        "patches": digest.hexdigest(),
        "sparse": hashlib.sha256("\n".join(SPARSE_PATTERNS).encode()).hexdigest(),
    }


def identity() -> dict[str, str]:
    """Everything the installed toolchain depends on: the source and how it was configured."""
    configuration = json.dumps(CMAKE_DEFINITIONS, sort_keys=True).encode()
    return {**source_identity(), "configuration": hashlib.sha256(configuration).hexdigest()}


def read_json(path: str) -> dict | None:
    try:
        with open(path, encoding="utf-8") as source:
            return json.load(source)
    except (OSError, ValueError):
        return None


def write_json(path: str, value: dict) -> None:
    with open(path, "w", encoding="utf-8") as destination:
        json.dump(value, destination, indent=2, sort_keys=True)
        destination.write("\n")


def prepare_source() -> None:
    """Make build-toolchain/src the submodule's revision with the patches applied, if it is not already."""
    wanted = source_identity()
    if read_json(SOURCE_STAMP) == wanted and os.path.isdir(SOURCE):
        return

    os.makedirs(WORK, exist_ok=True)
    if not os.path.isdir(SOURCE):
        # A worktree left registered by a deleted directory would refuse the add.
        run(["git", "worktree", "prune"], cwd=LLVM_PROJECT)
        run(["git", "worktree", "add", "--no-checkout", "--detach", SOURCE, wanted["llvm-project"]], cwd=LLVM_PROJECT)

    # Set every time, since the patterns are part of what the stamp compares. Setting them also updates the checkout.
    run(["git", "sparse-checkout", "set", "--no-cone", *SPARSE_PATTERNS], cwd=SOURCE)

    # Forced, so files an earlier set of patches changed go back to the revision's, and cleaned, so files they added
    # are gone and the patches can add them again.
    run(["git", "checkout", "--force", "--detach", wanted["llvm-project"]], cwd=SOURCE)
    run(["git", "clean", "--force", "-d", "--quiet"], cwd=SOURCE)
    for patch in patch_files():
        print("Applying " + os.path.relpath(patch, ROOT), flush=True)
        run(["git", "apply", "--whitespace=nowarn", patch], cwd=SOURCE)

    write_json(SOURCE_STAMP, wanted)


def configure() -> None:
    command = ["cmake", "-G", "Ninja", "-S", os.path.join(SOURCE, "llvm"), "-B", BUILD]
    command += ["-D" + name + "=" + value for name, value in CMAKE_DEFINITIONS.items()]
    command += ["-DCMAKE_INSTALL_PREFIX=" + INSTALL]
    run(command)


def build(jobs: int | None) -> None:
    # Taken before building, so a patch edited while the build runs leaves the toolchain stale rather than claiming it.
    built_from = identity()
    prepare_source()
    configure()

    command = ["ninja", "-C", BUILD]
    if jobs:
        command += ["-j", str(jobs)]
    run([*command, "install-distribution"])

    write_json(INSTALL_STAMP, built_from)
    print("Installed in " + os.path.relpath(bin_directory(), ROOT))


def bin_directory() -> str:
    return os.path.join(INSTALL, "bin")


def llvm_version() -> str:
    """The release the submodule is at, from LLVM's own CMake version file."""
    path = os.path.join(LLVM_PROJECT, "cmake", "Modules", "LLVMVersion.cmake")
    with open(path, encoding="utf-8") as source:
        text = source.read()
    fields = [re.search(rf"set\(LLVM_VERSION_{field}\s+(\d+)\)", text) for field in ("MAJOR", "MINOR", "PATCH")]
    return ".".join(match.group(1) if match else "?" for match in fields)


def description() -> str:
    """One line naming the installed toolchain, for a configure log."""
    installed = read_json(INSTALL_STAMP) or {}
    patches = len(patch_files())
    return "LLVM {} ({}) with {} patch{}, in {}".format(
        llvm_version(),
        installed.get("llvm-project", "?")[:12],
        patches,
        "" if patches == 1 else "es",
        os.path.relpath(bin_directory(), ROOT),
    )


def stale_reason() -> str | None:
    """Why the installed toolchain does not match what it would be built from now, or None if it does."""
    installed = read_json(INSTALL_STAMP)
    if installed is None:
        return "No toolchain is installed in " + os.path.relpath(INSTALL, ROOT) + "."

    wanted = identity()
    if installed.get("llvm-project") != wanted["llvm-project"]:
        return "The toolchain was built from llvm-project {}, and the submodule is at {}.".format(
            installed.get("llvm-project", "?")[:12], wanted["llvm-project"][:12]
        )
    if installed.get("patches") != wanted["patches"]:
        return "toolchain/patches changed since the toolchain was built."
    if installed.get("configuration") != wanted["configuration"]:
        return "tools/toolchain.py's configuration changed since the toolchain was built."
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    build_command = commands.add_parser("build", help="build and install the toolchain")
    build_command.add_argument("--jobs", type=int, help="compile jobs (ninja's default otherwise)")
    commands.add_parser("check", help="exit non-zero if the installed toolchain is stale")
    commands.add_parser("bin", help="print the directory the tools are installed in")
    options = parser.parse_args()

    if options.command == "build":
        for tool in ("cmake", "ninja"):
            if not shutil.which(tool):
                print(tool + " was not found. Install it with:  brew install " + tool, file=sys.stderr)
                return 1
        build(options.jobs)
        return 0

    if options.command == "check":
        reason = stale_reason()
        if reason:
            print(reason + "\nBuild it with:  tools/toolchain.py build", file=sys.stderr)
            return 1
        return 0

    print(bin_directory())
    return 0


if __name__ == "__main__":
    sys.exit(main())
