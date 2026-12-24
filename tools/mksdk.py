#!/usr/bin/env python3
"""Exports the SDK: headers, libraries, the compiler driver, cross files and pkg-config files,
written into one relocatable directory laid out as a sysroot for clang's DesktopOS target. The
top-level meson.build passes everything from the variables in-tree programs are built with; see
library/sdk.md for the layout.

Copies only what changed, keeping each file's modification time, so a build consuming the SDK
recompiles only what an OS change actually reached. Files the export no longer produces are
removed. Writes a depfile naming every header copied, since Meson knows the include roots
only as directories."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys

HEADER_SUFFIXES = (".h", ".hh", ".hpp", ".hxx", ".inc", ".def", ".ipp", ".tcc", ".modulemap")
SKIPPED_FILES = {"CMakeLists.txt", "OWNERS", "LICENSE"}


def wanted_header(path: str) -> bool:
    """Header files, including libc++'s extensionless ones, and nothing else from a tree
    that also holds sources, build files, test data or objects."""
    name = os.path.basename(path)
    if name.startswith(".") or name in SKIPPED_FILES or not os.path.isfile(path):
        return False
    if name.endswith(HEADER_SUFFIXES):
        return True
    if "." in name:
        return False
    # An extensionless file is a header only if it reads like one, which tells libc++'s <vector>
    # from an OWNERS file or capnp's binary test data.
    with open(path, "rb") as handle:
        start = handle.read(4096)
    return any(marker in start for marker in (b"#include", b"#ifndef", b"#pragma", b"#define", b"-*- C++ -*-"))


def skipped_directory(name: str) -> bool:
    # Meson's per-target object directories and private state, which share build trees with
    # generated headers.
    return name.startswith((".", "meson-")) or name.endswith(".p")


# The C library's traditional parts: see main.
EMPTY_LIBRARIES = ("m", "pthread", "dl", "rt")


class Export:
    def __init__(self, root: str):
        self.root = root
        self.written: set[str] = set()
        self.sources: list[str] = []

    def copy(self, source: str, destination: str) -> None:
        """Copies one file, keeping its time, unless an identical copy is already there."""
        target = os.path.join(self.root, destination)
        self.written.add(os.path.normpath(target))
        self.sources.append(source)
        try:
            existing = os.stat(target)
            current = os.stat(source)
            if existing.st_size == current.st_size and existing.st_mtime_ns == current.st_mtime_ns:
                return
        except OSError:
            pass
        os.makedirs(os.path.dirname(target), exist_ok=True)
        if os.path.lexists(target):
            os.unlink(target)
        shutil.copy2(source, target)

    def write(self, destination: str, text: str, executable: bool = False) -> None:
        """Writes generated text, leaving the file untouched when it already says the same."""
        target = os.path.join(self.root, destination)
        self.written.add(os.path.normpath(target))
        try:
            with open(target, encoding="utf-8") as handle:
                unchanged = handle.read() == text
        except OSError:
            unchanged = False
        if not unchanged:
            os.makedirs(os.path.dirname(target), exist_ok=True)
            if os.path.lexists(target):
                os.unlink(target)
            with open(target, "w", encoding="utf-8") as handle:
                handle.write(text)
        if executable:
            os.chmod(target, 0o755)

    def symlink(self, destination: str, pointee: str) -> None:
        target = os.path.join(self.root, destination)
        self.written.add(os.path.normpath(target))
        if os.path.islink(target) and os.readlink(target) == pointee:
            return
        os.makedirs(os.path.dirname(target), exist_ok=True)
        if os.path.lexists(target):
            os.unlink(target)
        os.symlink(pointee, target)

    def merge(self, source: str, destination: str, claimed: set[str]) -> None:
        """Copies the headers under `source` into `destination` unless an earlier root already
        put a file at the same path, as the earlier root would be found first on a search path.
        `claimed` holds the paths taken so far, relative to `destination`."""
        for directory, subdirectories, names in os.walk(source):
            subdirectories[:] = sorted(name for name in subdirectories if not skipped_directory(name))
            relative = os.path.relpath(directory, source)
            for name in sorted(names):
                path = os.path.normpath(os.path.join(relative, name))
                if path not in claimed and wanted_header(os.path.join(directory, name)):
                    claimed.add(path)
                    self.copy(os.path.join(directory, name), os.path.join(destination, path))

    def tree(self, source: str, destination: str) -> None:
        for directory, subdirectories, names in os.walk(source):
            subdirectories[:] = sorted(name for name in subdirectories if not skipped_directory(name))
            relative = os.path.relpath(directory, source)
            for name in sorted(names):
                if wanted_header(os.path.join(directory, name)):
                    self.copy(
                        os.path.join(directory, name), os.path.normpath(os.path.join(destination, relative, name))
                    )

    def remove_stale(self) -> None:
        for directory, _, names in os.walk(self.root, topdown=False):
            for name in names:
                path = os.path.normpath(os.path.join(directory, name))
                if path not in self.written:
                    os.unlink(path)
            if directory != self.root and not os.listdir(directory):
                os.rmdir(directory)


def run(command: list[str]) -> None:
    result = subprocess.run(command)
    if result.returncode != 0:
        sys.stderr.write(f"mksdk: command failed ({result.returncode:d}): {' '.join(command)}\n")
        raise SystemExit(result.returncode)


def copy_archive(export: Export, ar: str, source: str, destination: str) -> None:
    """Meson writes thin archives, which name their members by path in the build tree. The
    SDK's are ordinary archives, rewritten whenever the thin one or a member is newer."""
    target = os.path.join(export.root, destination)
    export.written.add(os.path.normpath(target))
    export.sources.append(source)
    members = subprocess.run([ar, "t", source], capture_output=True, text=True, check=True).stdout.split()
    base = os.path.dirname(source)
    newest = max(
        [os.stat(source).st_mtime_ns] + [os.stat(os.path.join(base, member)).st_mtime_ns for member in members]
    )
    if os.path.exists(target) and os.stat(target).st_mtime_ns >= newest:
        return
    os.makedirs(os.path.dirname(target), exist_ok=True)
    if os.path.exists(target):
        os.unlink(target)
    run([ar, "--format=gnu", "qcLs", target, source])


def rewrite_include(flag: str, trees: list[tuple[str, str]], header_directories: dict[str, str]) -> str:
    """Points an -I flag naming a directory in the tree at its exported copy under include/: a tree,
    or a directory headers were exported from, all of them to one directory, as opus's are."""
    if not flag.startswith("-I"):
        return flag
    path = os.path.normpath(flag[2:])
    if path in header_directories:
        return "-I${includedir}/" + header_directories[path] if header_directories[path] else "-I${includedir}"
    for destination, source in trees:
        if path == source or path.startswith(source + os.sep):
            return "-I${includedir}/" + os.path.normpath(os.path.join(destination, os.path.relpath(path, source)))
        relative = os.path.relpath(source, path)
        if not relative.startswith("..") and destination.endswith(relative):
            return "-I${includedir}/" + destination[: -len(relative)].rstrip("/")
    raise SystemExit(f"mksdk: {flag} names nothing the SDK exports")


def library_flag(name: str) -> str:
    stem = name[3:] if name.startswith("lib") else name
    for suffix in (".so", ".a"):
        if stem.endswith(suffix):
            stem = stem[: -len(suffix)]
    return "-l" + stem


def pairs(values: list[str]) -> list[tuple[str, str]]:
    result = []
    for value in values:
        key, _, rest = value.partition("=")
        result.append((key, rest))
    return result


def commit(source_root: str) -> str:
    result = subprocess.run(
        # No tag is looked for, so that a release's commit is named as any other is.
        ["git", "-C", source_root, "describe", "--always", "--dirty", "--abbrev=12", "--exclude=*"],
        capture_output=True,
        text=True,
    )
    return result.stdout.strip() if result.returncode == 0 else "unknown"


def rust_source(rustc: str) -> dict[str, str]:
    """The standard library's source in rustc's sysroot, and the name the prebuilt standard library gives it,
    `/rustc/<commit>`, which desktop-cargo maps the source back to (library/sdk.md#file-names)."""
    sysroot = subprocess.run([rustc, "--print", "sysroot"], capture_output=True, text=True, check=True).stdout.strip()
    report = subprocess.run([rustc, "-vV"], capture_output=True, text=True, check=True).stdout
    for line in report.splitlines():
        if line.startswith("commit-hash: "):
            name = "/rustc/" + line.removeprefix("commit-hash: ").strip()
            return {"path": os.path.join(sysroot, "lib", "rustlib", "src", "rust"), "name": name}
    raise SystemExit(f"mksdk: {rustc} -vV reports no commit, which names the standard library's source")


def meson_cross(description: dict) -> str:
    return f"""# Meson cross file for DesktopOS {description["architecture"]}, written by `ninja sdk`.
#
#   meson setup build --cross-file <sdk>/share/meson-cross.ini
#
# Paths are relative to this file, so the SDK can be moved. The compilers are the SDK's
# driver, which runs clang for the target with the SDK as its sysroot. See library/sdk.md.

[constants]
sdk = '@DIRNAME@' / '..'

[binaries]
c = sdk / 'bin' / 'desktop-cc'
cpp = sdk / 'bin' / 'desktop-c++'
ar = sdk / 'bin' / 'ar'
ranlib = sdk / 'bin' / 'ranlib'
strip = sdk / 'bin' / 'strip'
objcopy = sdk / 'bin' / 'objcopy'
pkg-config = 'pkg-config'

[properties]
pkg_config_libdir = sdk / 'lib' / 'pkgconfig'

[built-in options]
b_pie = false

[host_machine]
system = 'desktopos'
cpu_family = '{description["architecture"]}'
cpu = '{description["architecture"]}'
endian = 'little'
"""


def cmake_toolchain(description: dict) -> str:
    return f"""# CMake toolchain file for DesktopOS {description["architecture"]}, written by `ninja sdk`.
#
#   cmake -B build -DCMAKE_TOOLCHAIN_FILE=<sdk>/share/toolchain.cmake
#
# Paths are relative to this file, so the SDK can be moved. The platform's settings are in
# cmake/Platform/DesktopOS.cmake beside it. See library/sdk.md.

set(CMAKE_SYSTEM_NAME DesktopOS)
set(CMAKE_SYSTEM_PROCESSOR {description["architecture"]})

get_filename_component(DESKTOP_SDK "${{CMAKE_CURRENT_LIST_DIR}}/.." ABSOLUTE)
list(APPEND CMAKE_MODULE_PATH "${{DESKTOP_SDK}}/share/cmake")

set(CMAKE_C_COMPILER "${{DESKTOP_SDK}}/bin/desktop-cc")
set(CMAKE_CXX_COMPILER "${{DESKTOP_SDK}}/bin/desktop-c++")
set(CMAKE_AR "${{DESKTOP_SDK}}/bin/ar")
set(CMAKE_RANLIB "${{DESKTOP_SDK}}/bin/ranlib")
set(CMAKE_STRIP "${{DESKTOP_SDK}}/bin/strip")
set(CMAKE_OBJCOPY "${{DESKTOP_SDK}}/bin/objcopy")

set(CMAKE_FIND_ROOT_PATH "${{DESKTOP_SDK}}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(ENV{{PKG_CONFIG_LIBDIR}} "${{DESKTOP_SDK}}/lib/pkgconfig")
set(ENV{{PKG_CONFIG_PATH}} "")
"""


# CMake reads Platform/<CMAKE_SYSTEM_NAME>.cmake after the toolchain file, and has none for DesktopOS.
# These are the ELF settings a Unix platform file supplies, without run paths, which the Loader
# does not read.
CMAKE_PLATFORM = """# CMake platform settings for DesktopOS, written by `ninja sdk`. See library/sdk.md.

set(UNIX 1)
set_property(GLOBAL PROPERTY TARGET_SUPPORTS_SHARED_LIBS TRUE)

set(CMAKE_EXECUTABLE_SUFFIX "")
set(CMAKE_STATIC_LIBRARY_PREFIX "lib")
set(CMAKE_STATIC_LIBRARY_SUFFIX ".a")
set(CMAKE_SHARED_LIBRARY_PREFIX "lib")
set(CMAKE_SHARED_LIBRARY_SUFFIX ".so")
set(CMAKE_SHARED_MODULE_PREFIX "lib")
set(CMAKE_SHARED_MODULE_SUFFIX ".so")
set(CMAKE_FIND_LIBRARY_PREFIXES "lib")
set(CMAKE_FIND_LIBRARY_SUFFIXES ".so" ".a")
set(CMAKE_DL_LIBS "")

# Where find_library, find_path and find_package look, as a Unix platform file's /usr. The toolchain
# file's CMAKE_FIND_ROOT_PATH re-roots them at the SDK, so CMake's Find modules (FindZLIB, FindJPEG,
# FindPNG, FindOpenSSL, FindCURL) find the SDK's copies.
set(CMAKE_SYSTEM_PREFIX_PATH "/")
set(CMAKE_SYSTEM_INCLUDE_PATH "/include")
set(CMAKE_SYSTEM_LIBRARY_PATH "/lib")

foreach(language C CXX)
  set(CMAKE_SHARED_LIBRARY_${language}_FLAGS "-fPIC")
  set(CMAKE_SHARED_LIBRARY_CREATE_${language}_FLAGS "-shared")
  set(CMAKE_SHARED_MODULE_CREATE_${language}_FLAGS "-shared")
  set(CMAKE_SHARED_LIBRARY_SONAME_${language}_FLAG "-Wl,-soname,")
  set(CMAKE_${language}_COMPILE_OPTIONS_PIC "-fPIC")
  set(CMAKE_${language}_COMPILE_OPTIONS_PIE "")
  set(CMAKE_${language}_LINK_OPTIONS_PIE "")
  set(CMAKE_${language}_LINK_OPTIONS_NO_PIE "")
endforeach()
"""


def package(name: str, library: str | None, requires: list[str], cflags: list[str], version: str = "0") -> str:
    lines = [
        "prefix=${pcfiledir}/../..",
        "includedir=${prefix}/include",
        "libdir=${prefix}/lib",
        "",
        f"Name: {name}",
        f"Description: DesktopOS {name}",
        f"Version: {version}",
    ]
    if requires:
        lines.append("Requires: " + " ".join(requires))
    lines.append("Cflags: " + " ".join(cflags))
    lines.append("Libs: " + (f"-L${{libdir}} {library_flag(library)}" if library else ""))
    return "\n".join(lines) + "\n"


def toolchain_stamp(compiler: str) -> dict:
    """What tools/toolchain.py recorded it built the compiler from, which changes when the
    toolchain is rebuilt at the same path. Empty for a compiler installed some other way."""
    path = os.path.join(os.path.dirname(os.path.dirname(os.path.realpath(compiler))), "toolchain.json")
    try:
        with open(path, encoding="utf-8") as handle:
            return json.load(handle)
    except (OSError, ValueError):
        return {}


# What of the libc crate's source the SDK carries: the crate as it builds, without its tests,
# continuous-integration files and test generator.
LIBC_FILES = ("Cargo.toml", "build.rs", "LICENSE-APACHE", "LICENSE-MIT", "README.md")


def export_libc(export: Export, source: str, destination: str) -> None:
    for name in LIBC_FILES:
        export.copy(os.path.join(source, name), os.path.join(destination, name))
    for directory, subdirectories, names in os.walk(os.path.join(source, "src")):
        subdirectories.sort()
        relative = os.path.relpath(directory, source)
        for name in sorted(names):
            export.copy(os.path.join(directory, name), os.path.join(destination, relative, name))


# What of golang.org/x/sys the SDK carries: the module's description and licenses, and the packages DesktopOS has, each
# without its tests or the generators' own subdirectories.
X_SYS_FILES = ("go.mod", "LICENSE", "PATENTS", "README.md")
X_SYS_PACKAGES = ("unix", "cpu", "execabs")
# The release external/go-sys is pinned at. A clone made as README.md says fetches each submodule by its commit, without
# its tags, so the release is recorded here rather than read from git; where the checkout has the tags, it is checked
# against them. Move it with the submodule.
X_SYS_RELEASE = "v0.51.0"


def export_x_sys(export: Export, source: str, destination: str) -> str:
    """Exports golang.org/x/sys and returns its release, which ports.py compares with the release a port locks."""
    for name in X_SYS_FILES:
        export.copy(os.path.join(source, name), os.path.join(destination, name))
    for package in X_SYS_PACKAGES:
        for name in sorted(os.listdir(os.path.join(source, package))):
            path = os.path.join(source, package, name)
            if os.path.isfile(path) and not name.endswith("_test.go"):
                export.copy(path, os.path.join(destination, package, name))
    described = subprocess.run(
        ["git", "-C", source, "describe", "--tags", "--abbrev=0", "HEAD"], capture_output=True, text=True, check=False
    )
    if described.returncode == 0 and described.stdout.strip() != X_SYS_RELEASE:
        raise SystemExit(
            f"mksdk: {source} is at {described.stdout.strip()}, but X_SYS_RELEASE in tools/mksdk.py says"
            f" {X_SYS_RELEASE}: move it with the submodule"
        )
    return X_SYS_RELEASE


def depfile_path(path: str) -> str:
    """Names a file under the build directory, where ninja runs this, relative to it, as ninja
    names the outputs that generate it: an absolute name would be a second node, and ninja would
    not see the file change until the build after the one that regenerated it."""
    relative = os.path.relpath(path)
    return path if relative.startswith("..") else relative


def depfile_escape(path: str) -> str:
    return path.replace("\\", "\\\\").replace(" ", "\\ ").replace("#", "\\#").replace("$", "$$")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-root", required=True)
    parser.add_argument("--output", required=True, help="the SDK directory")
    parser.add_argument("--stamp", required=True)
    parser.add_argument("--depfile", required=True)
    parser.add_argument("--architecture", required=True)
    parser.add_argument("--triple", required=True, help="the target clang compiles and links for")
    parser.add_argument("--tool", action="append", default=[], help="NAME=PATH of a build tool")
    parser.add_argument("--driver", required=True)
    parser.add_argument("--link-tool", required=True)
    parser.add_argument("--icon-tool", required=True)
    parser.add_argument("--share", action="append", default=[], help="DEST=SRC: a source file under share/")
    parser.add_argument("--compile-flag", action="append", default=[])
    parser.add_argument("--c-flag", action="append", default=[])
    parser.add_argument("--cxx-flag", action="append", default=[])
    parser.add_argument("--cxx-include", action="append", default=[], help="an -I flag of libc++'s headers, in order")
    parser.add_argument("--include", action="append", default=[], help="an -I flag of the global path, in order")
    parser.add_argument("--tree", action="append", default=[], help="DEST=SRC: headers not on the global path")
    parser.add_argument("--version", required=True, help="the version of DesktopOS the tree is (version.txt)")
    parser.add_argument("--header", action="append", default=[], help="DEST=SRC: a generated header")
    parser.add_argument("--shared-library", action="append", default=[])
    parser.add_argument("--archive", action="append", default=[], help="NAME=PATH")
    parser.add_argument("--program-link-arg", action="append", default=[], help="a clang argument for programs")
    parser.add_argument("--shared-link-arg", action="append", default=[], help="a clang argument for libraries")
    parser.add_argument("--package", action="append", default=[], help="NAME=LIBRARY, LIBRARY may be empty")
    parser.add_argument("--package-version", action="append", default=[], help="NAME=VERSION")
    parser.add_argument("--package-requires", action="append", default=[], help="NAME=REQUIRED")
    parser.add_argument("--package-cflag", action="append", default=[], help="NAME=FLAG")
    parser.add_argument("--cargo-driver", required=True, help="tools/desktop-cargo.py")
    parser.add_argument("--rust-stamp", required=True, help="what tools/toolchain.py built Rust from")
    parser.add_argument("--rust-libc", required=True, help="the libc crate the standard library was built with")
    parser.add_argument("--go-driver", required=True, help="tools/desktop-go.py")
    parser.add_argument("--go-root", required=True, help="the Go tree tools/toolchain.py installed")
    parser.add_argument("--go-stamp", required=True, help="what tools/toolchain.py built Go from")
    parser.add_argument("--go-x-sys", required=True, help="golang.org/x/sys, as tools/toolchain.py prepared it")
    options = parser.parse_args()

    source_root = os.path.normpath(options.source_root)
    export = Export(os.path.normpath(options.output))
    os.makedirs(export.root, exist_ok=True)
    tools = dict(pairs(options.tool))

    # Headers, where clang's DesktopOS driver looks for them in a sysroot: libc++'s in
    # include/c++/v1 and everything else in include/, searched in that order with the compiler's
    # own headers between them, so libc++ reaches the C library's with #include_next. Each is
    # merged from its roots in search order, so an earlier root's header hides a later one's as
    # it does in the tree: the libc++ override hides libc++'s own, and library/base/mlibc's
    # hides mlibc's.
    libcxx: set[str] = set()
    for flag in options.cxx_include:
        export.merge(os.path.normpath(flag[2:]), os.path.join("include", "c++", "v1"), libcxx)
    general: set[str] = set()
    header_directories: dict[str, str] = {}
    for flag in options.include:
        export.merge(os.path.normpath(flag[2:]), "include", general)
    for destination, source in pairs(options.header):
        if os.path.normpath(destination) in general:
            raise SystemExit(f"mksdk: {destination} is already exported from an include root")
        general.add(os.path.normpath(destination))
        export.copy(source, os.path.join("include", destination))
        header_directories.setdefault(os.path.dirname(os.path.normpath(source)), os.path.dirname(destination))
    trees = [(destination, os.path.normpath(source)) for destination, source in pairs(options.tree)]
    for destination, source in trees:
        export.tree(source, os.path.join("include", destination))

    # Libraries.
    for path in options.shared_library:
        export.copy(path, os.path.join("lib", os.path.basename(path)))
    for name, path in pairs(options.archive):
        copy_archive(export, tools["ar"], path, os.path.join("lib", name))
    # The libraries other Unix systems split the C library into. Here libbase is all of them, so they
    # are empty archives, as musl's are, for builds that link -lm or -lpthread unconditionally.
    for name in EMPTY_LIBRARIES:
        export.write(os.path.join("lib", "lib" + name + ".a"), "!<arch>\n")

    # The driver, and the link step it shares with the tree.
    export.copy(options.driver, os.path.join("bin", "desktop-cc"))
    export.symlink(os.path.join("bin", "desktop-c++"), "desktop-cc")
    export.copy(options.link_tool, os.path.join("share", "link-and-split.py"))
    # The icon compiler, so a bundle can carry its own set, as the system's are made.
    export.copy(options.icon_tool, os.path.join("share", "mkicons.py"))
    # Sources a program compiles into itself, such as the font manager for one with its own Skia.
    for destination, source in pairs(options.share):
        export.copy(source, os.path.join("share", destination))
    # Rust: the cargo driver, and the libc crate it patches in for crates.io's, the one the
    # toolchain's standard library for the target was built with.
    export.copy(options.cargo_driver, os.path.join("bin", "desktop-cargo"))
    export_libc(export, options.rust_libc, os.path.join("share", "rust", "libc"))
    try:
        with open(options.rust_stamp, encoding="utf-8") as handle:
            rust_identity = json.load(handle)
    except (OSError, ValueError) as error:
        raise SystemExit(
            f"mksdk: Rust is not built ({options.rust_stamp}). Build it with:  tools/toolchain.py build"
        ) from error
    # Go: the go driver, which runs the installed toolchain for the SDK's architecture, and
    # golang.org/x/sys with DesktopOS's files, which ports put in place of the release they vendor.
    export.copy(options.go_driver, os.path.join("bin", "desktop-go"))
    x_sys_version = export_x_sys(export, options.go_x_sys, os.path.join("share", "go", "x-sys"))
    try:
        with open(options.go_stamp, encoding="utf-8") as handle:
            go_identity = json.load(handle)
    except (OSError, ValueError) as error:
        raise SystemExit(
            f"mksdk: Go is not built ({options.go_stamp}). Build it with:  tools/toolchain.py go"
        ) from error
    # GNU format for the reason cross/aarch64-elf.ini gives.
    # ranlib is llvm-ar's s operation: a host ranlib cannot index bitcode members either.
    wrappers = (
        ("ar", tools["ar"], " --format=gnu"),
        ("ranlib", tools["ar"], " --format=gnu s"),
        ("objcopy", tools["objcopy"], ""),
        ("strip", tools["strip"], ""),
        ("nm", tools["nm"], ""),
    )
    for name, tool, extra in wrappers:
        export.write(os.path.join("bin", name), f'#!/bin/sh\nexec "{tool}"{extra} "$@"\n', executable=True)
    # The build machine's pkg-config over this SDK's packages, for builds that take a pkg-config program
    # rather than a directory, as Meson's cross file and CMake's toolchain file do. DESKTOP_PKG_CONFIG_PATH
    # adds directories, for libraries a port builds itself.
    export.write(
        os.path.join("bin", "desktop-pkg-config"),
        "#!/bin/sh\n"
        'sdk="$(cd "$(dirname "$0")/.." && pwd)"\n'
        'PKG_CONFIG_LIBDIR="$sdk/lib/pkgconfig" PKG_CONFIG_PATH="$DESKTOP_PKG_CONFIG_PATH" PKG_CONFIG_SYSROOT_DIR= '
        'exec pkg-config "$@"\n',
        executable=True,
    )

    description = {
        "architecture": options.architecture,
        "version": options.version,
        "commit": commit(source_root),
        "triple": options.triple,
        "tools": {name: {"path": path, "resolved": os.path.realpath(path)} for name, path in sorted(tools.items())},
        "toolchain": toolchain_stamp(tools["clang"]),
        "rust": {
            "cargo": tools["cargo"],
            "rustc": tools["rustc"],
            "stamp": os.path.realpath(options.rust_stamp),
            "identity": rust_identity,
            "source": rust_source(tools["rustc"]),
        },
        "go": {
            "root": os.path.realpath(options.go_root),
            "stamp": os.path.realpath(options.go_stamp),
            "identity": go_identity,
            "x-sys": x_sys_version,
        },
        "compile": {
            "common": options.compile_flag,
            "c": options.c_flag,
            "c++": options.cxx_flag,
        },
        "link": {"program": options.program_link_arg, "shared": options.shared_link_arg},
    }
    export.write(os.path.join("share", "desktop-sdk.json"), json.dumps(description, indent=2) + "\n")
    export.write(os.path.join("share", "meson-cross.ini"), meson_cross(description))
    export.write(os.path.join("share", "toolchain.cmake"), cmake_toolchain(description))
    export.write(os.path.join("share", "cmake", "Platform", "DesktopOS.cmake"), CMAKE_PLATFORM)

    # pkg-config.
    versions = dict(pairs(options.package_version))
    requires: dict[str, list[str]] = {}
    for name, required in pairs(options.package_requires):
        requires.setdefault(name, []).append(required)
    cflags: dict[str, list[str]] = {}
    for name, flag in pairs(options.package_cflag):
        cflags.setdefault(name, []).append(rewrite_include(flag, trees, header_directories))
    for name, library in pairs(options.package):
        export.write(
            os.path.join("lib", "pkgconfig", name + ".pc"),
            package(name, library or None, requires.get(name, []), cflags.get(name, []), versions.get(name, "0")),
        )

    export.remove_stale()

    with open(options.depfile, "w", encoding="utf-8") as handle:
        handle.write(depfile_escape(options.stamp) + ":")
        for source in sorted(set(export.sources)):
            handle.write(" \\\n  " + depfile_escape(depfile_path(source)))
        handle.write("\n")
    with open(options.stamp, "w", encoding="utf-8") as handle:
        handle.write(description["commit"] + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
