#!/usr/bin/env python3
"""Cross-compiles lldb-server against the SDK, with LLVM's own CMake build, from the debugger's worktree that
tools/toolchain.py prepares (build/toolchain/lldb-src), and copies it out. See ports/lldb/README.md.

    build-lldb-server.py --sdk SDK --stamp STAMP --build DIR --output FILE

LLVM's build runs tools it builds for the build machine (TableGen) on the way. llvm-tblgen and clang-tblgen come from
the toolchain's own build, which is the same revision; lldb-tblgen, which the toolchain does not build, is compiled here
from its four sources against that build's libraries, since a whole host build of LLVM for it would take longer than
the rest.

The CMake build is configured once and then left to track its sources, including the SDK's headers, which the export
keeps the times of. It is configured again from nothing when the toolchain or the SDK's flags change, which CMake does
not see. Nor does it see what the driver adds to every link, the base libraries and the startup archive, so the
program is linked again whenever the SDK was exported again since its last build."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import compilercache

import toolchain

# The build, apart from the paths below. lldb-server's dependencies only: no tests, documentation or tools LLVM would
# otherwise build, no optional libraries, and no Python or other scripting, which lldb-server has no use for.
DEFINITIONS = {
    "CMAKE_BUILD_TYPE": "Release",
    # The system's headers, which the process plugin includes, are C++20.
    "CMAKE_CXX_STANDARD": "20",
    "LLVM_ENABLE_PROJECTS": "clang;lldb",
    "LLVM_ENABLE_PIC": "OFF",
    "LLVM_ENABLE_ZLIB": "OFF",
    "LLVM_ENABLE_ZSTD": "OFF",
    "LLVM_ENABLE_LIBXML2": "OFF",
    "LLVM_ENABLE_LIBEDIT": "OFF",
    "LLVM_ENABLE_LIBPFM": "OFF",
    "LLVM_INCLUDE_TESTS": "OFF",
    "LLVM_INCLUDE_BENCHMARKS": "OFF",
    "LLVM_INCLUDE_EXAMPLES": "OFF",
    "LLVM_INCLUDE_DOCS": "OFF",
    "LLVM_INCLUDE_UTILS": "OFF",
    "LLVM_ENABLE_BINDINGS": "OFF",
    "LLVM_BUILD_TOOLS": "OFF",
    "CLANG_INCLUDE_TESTS": "OFF",
    "CLANG_INCLUDE_DOCS": "OFF",
    "CLANG_ENABLE_STATIC_ANALYZER": "OFF",
    "CLANG_ENABLE_ARCMT": "OFF",
    "CLANG_BUILD_TOOLS": "OFF",
    "LLDB_INCLUDE_TESTS": "OFF",
    "LLDB_ENABLE_PYTHON": "OFF",
    "LLDB_ENABLE_LUA": "OFF",
    "LLDB_ENABLE_LIBEDIT": "OFF",
    "LLDB_ENABLE_CURSES": "OFF",
    "LLDB_ENABLE_LIBXML2": "OFF",
    "LLDB_ENABLE_LZMA": "OFF",
    # Linking lldb-server with ThinLTO takes most of the machine's memory.
    "LLVM_PARALLEL_LINK_JOBS": "1",
}

# The code generator each architecture's build includes, which LLVM requires one of.
TARGETS = {"aarch64": "AArch64", "x86_64": "X86"}

TABLEGEN_SOURCES = [
    "LLDBOptionDefEmitter.cpp",
    "LLDBPropertyDefEmitter.cpp",
    "LLDBTableGen.cpp",
    "LLDBTableGenUtils.cpp",
]


def run(command: list[str], **options) -> None:
    result = subprocess.run(command, **options)
    if result.returncode != 0:
        sys.stderr.write(f"build-lldb-server: command failed ({result.returncode:d}): {' '.join(command)}\n")
        raise SystemExit(result.returncode)


def build_tblgen(build: str) -> str:
    """lldb-tblgen for the build machine, built again when one of its sources is newer."""
    source = os.path.join(toolchain.LLDB_SOURCE, "lldb", "utils", "TableGen")
    sources = [os.path.join(source, name) for name in TABLEGEN_SOURCES]
    llvm = toolchain.BUILD
    libraries = [
        os.path.join(llvm, "lib", "lib" + name + ".a") for name in ("LLVMTableGen", "LLVMSupport", "LLVMDemangle")
    ]
    output = os.path.join(build, "host", "lldb-tblgen")
    inputs = sources + libraries
    if os.path.exists(output) and all(os.stat(path).st_mtime_ns <= os.stat(output).st_mtime_ns for path in inputs):
        return output
    os.makedirs(os.path.dirname(output), exist_ok=True)
    # The host compiler, built as the toolchain's LLVM was: C++17 without RTTI.
    run(
        [
            "/usr/bin/c++",
            "-std=c++17",
            "-O2",
            "-fno-rtti",
            "-DNDEBUG",
            "-I" + os.path.join(toolchain.LLDB_SOURCE, "llvm", "include"),
            "-I" + os.path.join(llvm, "include"),
            *sources,
            *libraries,
            "-lz",
            "-o",
            output,
        ]
    )
    return output


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sdk", required=True, help="the SDK directory")
    parser.add_argument("--stamp", required=True, help="the SDK export's stamp")
    parser.add_argument("--build", required=True, help="the CMake build directory")
    parser.add_argument("--output", required=True, help="where to copy lldb-server")
    options = parser.parse_args()
    # CMake resolves relative paths against the directory it builds in.
    for name in ("sdk", "stamp", "build", "output"):
        setattr(options, name, os.path.abspath(getattr(options, name)))

    # Files named relative to the repository, as the rest of the system's are (building.md#file-names).
    os.environ["DESKTOP_SOURCE_ROOT"] = toolchain.ROOT
    compilercache.use_for_sdk()

    reason = toolchain.lldb_stale_reason()
    if reason:
        sys.stderr.write(f"build-lldb-server: {reason}\n  Prepare it with:  tools/toolchain.py prepare\n")
        return 1

    with open(os.path.join(options.sdk, "share", "desktop-sdk.json"), encoding="utf-8") as handle:
        description = json.load(handle)
    architecture = description["architecture"]
    triple = description["triple"]

    tblgen = build_tblgen(options.build)
    native = os.path.join(toolchain.BUILD, "bin")
    definitions = {
        **DEFINITIONS,
        "CMAKE_TOOLCHAIN_FILE": os.path.join(options.sdk, "share", "toolchain.cmake"),
        "LLVM_TARGETS_TO_BUILD": TARGETS[architecture],
        "LLVM_HOST_TRIPLE": triple,
        "LLVM_DEFAULT_TARGET_TRIPLE": triple,
        "LLVM_NATIVE_TOOL_DIR": native,
        "LLVM_TABLEGEN": os.path.join(native, "llvm-tblgen"),
        "CLANG_TABLEGEN": os.path.join(native, "clang-tblgen"),
        "LLDB_TABLEGEN": tblgen,
    }

    # Configured again from nothing when the configuration changes, since CMake keeps what it found in its cache. That
    # includes what CMake cannot see: the compiler, which a rebuilt toolchain replaces at the same path and whose
    # precompiled headers a new one refuses, and the flags the SDK and the driver add to every compile and link.
    cmake = os.path.join(options.build, "cmake")
    with open(os.path.join(options.sdk, "bin", "desktop-cc"), "rb") as handle:
        driver = hashlib.sha256(handle.read()).hexdigest()
    identity = {
        "definitions": definitions,
        "toolchain": toolchain.read_json(toolchain.INSTALL_STAMP),
        "compile": description["compile"],
        "link": description["link"],
        "driver": driver,
        "source root": toolchain.ROOT,
    }
    configuration = hashlib.sha256(json.dumps(identity, sort_keys=True).encode()).hexdigest()
    configured_marker = os.path.join(cmake, "configuration")
    try:
        with open(configured_marker, encoding="utf-8") as handle:
            configured = handle.read()
    except OSError:
        configured = None
    if configured != configuration or not os.path.exists(os.path.join(cmake, "build.ninja")):
        if os.path.exists(cmake):
            shutil.rmtree(cmake)
        command = ["cmake", "-G", "Ninja", "-S", os.path.join(toolchain.LLDB_SOURCE, "llvm"), "-B", cmake]
        command += ["-D" + name + "=" + value for name, value in definitions.items()]
        run(command)
        with open(configured_marker, "w", encoding="utf-8") as handle:
            handle.write(configuration)

    # Linked again after an export, for the libraries the driver adds that CMake does not track.
    program = os.path.join(cmake, "bin", "lldb-server")
    export_marker = os.path.join(options.build, "sdk-export")
    export = str(os.stat(options.stamp).st_mtime_ns)
    try:
        with open(export_marker, encoding="utf-8") as handle:
            previous = handle.read()
    except OSError:
        previous = None
    if previous != export and os.path.exists(program):
        os.unlink(program)

    run(["ninja", "-C", cmake, "lldb-server"])
    with open(export_marker, "w", encoding="utf-8") as handle:
        handle.write(export)

    # A fresh time, so the copy is newer than the export that caused this run.
    shutil.copy(program, options.output)
    return 0


if __name__ == "__main__":
    sys.exit(main())
