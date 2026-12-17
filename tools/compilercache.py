"""ccache in front of the compilers of the builds the tree runs, where it is installed: one cache for every build
directory and architecture, build/ccache, which outlives them. A build made again from nothing, after its directory was
removed or the checkout moved to another commit and back, then compiles only what it has not compiled before. See
building.md#the-compiler-cache.

ccache takes its settings ahead of the compiler, so a build names the cache in its own files, and a plain `ninja` uses
the same one as the tools here."""

from __future__ import annotations

import os
import shlex
import shutil
import sys

import hosttools
from layout import BUILD, ROOT

CACHE = os.path.join(BUILD, "ccache")


def launcher(*settings: str) -> list[str]:
    """What to put ahead of a compiler, with more of ccache's settings in `settings`, or nothing where ccache is not
    installed. ccache knows a compiler by its file's time and size, which a rebuilt toolchain changes."""
    ccache = hosttools.find("ccache")
    if not ccache:
        return []

    # How large the cache may grow, where nothing says so yet: a twentieth of the disk, from 20 GB to 100.
    configuration = os.path.join(CACHE, "ccache.conf")
    if not os.path.exists(configuration):
        os.makedirs(CACHE, exist_ok=True)
        with open(configuration, "w", encoding="utf-8") as output:
            output.write(f"max_size = {max(20, min(100, shutil.disk_usage(ROOT).total // 20 // 10**9))}G\n")
    return [ccache, f"cache_dir={CACHE}", *settings]


def cmake_definitions() -> dict[str, str]:
    """`launcher` as CMake takes it. LLVM's build precompiles headers, which ccache caches a compile with only when
    told that its macros may differ from the header's unseen; clang itself refuses a header they do not match."""
    command = ";".join(launcher("sloppiness=pch_defines,time_macros"))
    return {f"CMAKE_{language}_COMPILER_LAUNCHER": command for language in ("C", "CXX")} if command else {}


def meson_binaries(c: str, cpp: str) -> str:
    """A machine file's [binaries] that name these compilers, with ccache ahead of them where it is installed."""
    return f"[binaries]\nc = {[*launcher(), c]!r}\ncpp = {[*launcher(), cpp]!r}\n"


def meson_arguments(toolchain_bin: str) -> list[str]:
    """What `meson setup` takes after an architecture's own cross file to run the toolchain's compilers through
    ccache, and the build machine's, which are clang's on Linux too: Meson would choose GCC where both are installed,
    and first-party code is kept free of the warnings clang gives."""
    host = ("cc", "c++") if sys.platform == "darwin" else ("clang", "clang++")
    files = {
        "--cross-file": meson_binaries(os.path.join(toolchain_bin, "clang"), os.path.join(toolchain_bin, "clang++")),
        "--native-file": meson_binaries(*host),
    }
    arguments = []
    for option, text in files.items():
        # Beside the build directories rather than in one, which Meson empties to set it up again.
        path = os.path.join(BUILD, "meson-" + option.strip("-").replace("-file", ".ini"))
        os.makedirs(BUILD, exist_ok=True)
        with open(path, "w", encoding="utf-8") as output:
            output.write("# Written by tools/compilercache.py.\n" + text)
        arguments += [option, path]
    return arguments


def use_for_sdk() -> None:
    """Has the SDK's driver run its compiles through ccache in the builds this process starts."""
    if command := launcher("sloppiness=pch_defines,time_macros"):
        os.environ["DESKTOP_COMPILER_LAUNCHER"] = shlex.join(command)
