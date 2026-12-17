#!/usr/bin/env python3
"""Build the compiler, linker and binary tools the system is built with, from external/llvm-project, rustc and cargo
against them, and Go's toolchain.

    tools/toolchain.py build              configure and build what is out of date, then install it
    tools/toolchain.py build --jobs 6     the same with fewer compile jobs
    tools/toolchain.py check              exit non-zero, saying why, if the installed toolchain is stale
    tools/toolchain.py check --rust       the same for rustc and cargo
    tools/toolchain.py go                 build and install Go alone, and prepare golang.org/x/sys
    tools/toolchain.py check --go         exit non-zero, saying why, if Go or golang.org/x/sys is stale
    tools/toolchain.py check --lldb       the same for the debugger's source, build/toolchain/lldb-src
    tools/toolchain.py prepare            apply the patches to the worktrees and Go's source without building
    tools/toolchain.py save llvm          write build/toolchain/src's commits back over toolchain/patches/llvm
    tools/toolchain.py lldb               build lldb for this machine from the debugger's source
    tools/toolchain.py bindgen            build libclang and bindgen, for ports that bind C++ from Rust
    tools/toolchain.py check --bindgen    exit non-zero, saying why, if they are stale
    tools/toolchain.py capnp              build the Cap'n Proto compiler the schemas are compiled with
    tools/toolchain.py bin                print the directory the tools are installed in

The toolchain is clang, lld and the LLVM binary tools, built from the same llvm-project revision as the runtimes
(libc++, libc++abi, libunwind, compiler-rt, llvm-libc) with the patches in toolchain/patches/llvm applied. Building from
the submodule rather than taking an installed LLVM means the compiler and the runtimes are one revision, the version
changes only when the submodule does, and the compiler can carry the DesktopOS target. See toolchain/README.md.

The patches are committed with git am in a sparse git worktree of the submodule, build/toolchain/src, so the submodule
itself stays the upstream revision. The worktree is reset and the patches applied again only when the revision or a
patch changes, and a file the patches leave as it was keeps its modification time, so changing one patch rebuilds only
what includes the files it changes.

The debugger is built from a second worktree, build/toolchain/lldb-src, with the compiler's patches and then
toolchain/patches/lldb. The system build cross-compiles lldb-server from it against its own SDK, and `lldb` builds the
client for this machine from it, against the LLVM and clang libraries of the compiler's build, in
build/toolchain/lldb-host. It is apart from the compiler's worktree so the debugger's patches, which change LLVM's
support headers for DesktopOS as a host, never touch the files the compiler is built from.

The installed toolchain records what it was built from in build/toolchain/install/toolchain.json. `check` compares
that with the submodule, the patches and this script's configuration, which is how a Meson configure (through
tools/check-toolchain.py) refuses a toolchain left behind by a submodule bump.

Rust is built from a release's source archive, pinned by version and hash below, with toolchain/patches/rust applied,
and linked against the LLVM libraries of the build above rather than Rust's own copy of LLVM. It is installed in the
same directory and recorded in build/toolchain/install/rust.json, apart from toolchain.json, so building Rust or
changing its patches leaves the C toolchain, and every build directory configured with it, current.

Go is built the same way from its release's source archive, with toolchain/patches/go applied, by make.bash and the
same release's build for this machine, and installed as build/toolchain/install/go, recorded in go.json. It uses
nothing of LLVM's.

The Cap'n Proto compiler the schemas are compiled with has to be the version of external/capnproto. `build` builds it
from there, in build/toolchain/capnp, when the machine has no capnp of that version, as a Linux distribution seldom
does."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.request

import compilercache
import parallelism

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LLVM_PROJECT = os.path.join(ROOT, "external", "llvm-project")
PATCHES = os.path.join(ROOT, "toolchain", "patches", "llvm")
WORK = os.path.join(ROOT, "build", "toolchain")
SOURCE = os.path.join(WORK, "src")
BUILD = os.path.join(WORK, "llvm")
INSTALL = os.path.join(WORK, "install")
SOURCE_STAMP = os.path.join(WORK, "source.json")
LLDB_SOURCE = os.path.join(WORK, "lldb-src")
LLDB_SOURCE_STAMP = os.path.join(WORK, "lldb-source.json")
LLDB_HOST = os.path.join(WORK, "lldb-host")
LLDB_HOST_STAMP = os.path.join(LLDB_HOST, "lldb.json")
INSTALL_STAMP = os.path.join(INSTALL, "toolchain.json")
BINDGEN_STAMP = os.path.join(INSTALL, "bindgen.json")

# The build machine's Cap'n Proto compiler, where nothing else installed one of the version the tree has. It is apart
# from the compiler's installation, and recorded in capnp.json beside it. The top-level meson.build prefers it.
CAPNP = os.path.join(ROOT, "external", "capnproto")
CAPNP_BUILD = os.path.join(WORK, "capnp-build")
CAPNP_INSTALL = os.path.join(WORK, "capnp")
CAPNP_STAMP = os.path.join(CAPNP_INSTALL, "capnp.json")
CAPNP_DEFINITIONS = {
    "CMAKE_BUILD_TYPE": "Release",
    "BUILD_TESTING": "OFF",
    "BUILD_SHARED_LIBS": "OFF",
    "WITH_OPENSSL": "OFF",
    "WITH_ZLIB": "OFF",
    "WITH_FIBERS": "OFF",
}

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
    # lld's Mach-O linker, which is built with the rest, includes a header of the Mac's that libunwind has a copy of.
    *([] if sys.platform == "darwin" else ["/libunwind/include/mach-o/"]),
]

# The debugger's worktree: the compiler's projects, which lldb-server is built with, and lldb. Its patches are applied
# after the compiler's. Neither is part of the toolchain's identity, since the toolchain does not include lldb, so
# changing them leaves the compiler, and Rust built against it, current. See toolchain/README.md#the-debugger.
LLDB_PATCHES = os.path.join(ROOT, "toolchain", "patches", "lldb")
LLDB_SPARSE_PATTERNS = [
    *SPARSE_PATTERNS,
    "/lldb/",
    "!/lldb/test/",
    "!/lldb/unittests/",
]

# The ref marking the last of the compiler's patches in the debugger's worktree, which its own patches follow, so they
# can be exported apart. Refs under refs/worktree/ belong to one worktree, so the submodule's repository has no such
# name.
COMPILER_PATCHED = "refs/worktree/compiler"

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
    # What a 16 GB machine has the memory for. host_definitions sets what this one has, outside the recorded
    # configuration.
    "LLVM_PARALLEL_LINK_JOBS": "2",
}

# Linking clang statically takes several GB.
LINK_MEMORY_GB = 8

# lldb for this machine: a standalone build of lldb alone, linked with the LLVM and clang libraries the compiler's build
# above made from the same revision, so it compiles lldb and nothing else. Its own patches reach only lldb's files; the
# compiler's are in the libraries already, and the debugger's changes to LLVM's support library are for DesktopOS as a
# host. The system's libedit, curses and libxml2 (which reads the server's library list) are used, and nothing a package
# manager installed. No Python: commands are lldb's own. Only the `lldb` target is built, so not debugserver, which
# debugging DesktopOS does not need and which would have to be signed.
LLDB_HOST_DEFINITIONS = {
    "CMAKE_BUILD_TYPE": "Release",
    "LLVM_DIR": os.path.join(BUILD, "lib", "cmake", "llvm"),
    "Clang_DIR": os.path.join(BUILD, "lib", "cmake", "clang"),
    "LLVM_ENABLE_ASSERTIONS": "OFF",
    "LLDB_INCLUDE_TESTS": "OFF",
    "LLDB_ENABLE_PYTHON": "OFF",
    "LLDB_ENABLE_LUA": "OFF",
    "LLDB_ENABLE_SWIG": "OFF",
    "LLDB_ENABLE_LIBEDIT": "ON",
    "LLDB_ENABLE_CURSES": "ON",
    "LLDB_ENABLE_LIBXML2": "ON",
    "LLDB_ENABLE_LZMA": "OFF",
    "LLDB_ENABLE_TREESITTER": "OFF",
    "LLDB_USE_SYSTEM_DEBUGSERVER": "ON",
    "LLVM_PARALLEL_LINK_JOBS": "2",
}

# bindgen, which generates Rust bindings to C and C++ headers, for ports whose build runs it, as Chromium's does. It
# parses headers with libclang, which must know the DesktopOS targets, so it is the compiler's build's: the `libclang`
# target of build/toolchain/llvm, which leaves clang as it is. bindgen itself is crates.io's bindgen-cli at this
# release, Chromium's, built with the toolchain's cargo from the lock file it ships. Both are installed beside rustc,
# bin/bindgen and lib/LIBCLANG, where Chromium's build looks for them, and recorded in bindgen.json, apart from
# toolchain.json, so building them changes nothing a build directory depends on.
BINDGEN_VERSION = "0.73.2"
LIBCLANG = "libclang.dylib" if sys.platform == "darwin" else "libclang.so"
BINDGEN_BUILD = os.path.join(WORK, "bindgen")

# Rust. The source archive carries the crates the build needs (vendor/), so nothing is fetched while building but the
# previous release's compiler that Rust's bootstrap builds with. See toolchain/README.md#rust.
RUST_VERSION = "1.100.1"
RUST_SOURCE_SHA256 = "0478d9d8c0e462dfc51bc277c77dab80de8f93d83a39ad8f258bf92e6678a5ad"
RUST_SOURCE_URL = f"https://static.rust-lang.org/dist/rustc-{RUST_VERSION}-src.tar.xz"
RUST_PATCHES = os.path.join(ROOT, "toolchain", "patches", "rust")
DOWNLOADS = os.path.join(WORK, "downloads")
RUST_SOURCE = os.path.join(WORK, "rust-src")
RUST_BUILD = os.path.join(WORK, "rust")
RUST_CONFIG = os.path.join(RUST_BUILD, "bootstrap.toml")
RUST_SOURCE_STAMP = os.path.join(WORK, "rust-source.json")
RUST_INSTALL_STAMP = os.path.join(INSTALL, "rust.json")

# The libc crate, through which std and the crates that call the C library bind it. Its DesktopOS module is a patch
# series, toolchain/patches/libc, applied with git am to a worktree of the submodule at build/toolchain/libc-src.
LIBC = os.path.join(ROOT, "external", "rust-libc")
LIBC_PATCHES = os.path.join(ROOT, "toolchain", "patches", "libc")
LIBC_SOURCE = os.path.join(WORK, "libc-src")
LIBC_SOURCE_STAMP = os.path.join(WORK, "libc-source.json")

# The tree's own cargo packages. Their crates.io dependencies are vendored into build/toolchain/crates when the
# toolchain is built, from each package's Cargo.lock, so building them fetches nothing.
CARGO_PACKAGES = ["toolchain/libc-test", "apps/testsuite/sdk/rust"]
CRATES = os.path.join(WORK, "crates")
CRATES_STAMP = os.path.join(WORK, "crates.json")

# Go. The release's source archive, pinned by version and hash, with toolchain/patches/go applied, built by make.bash
# with the same release's build for this machine, which is at least as new as any release Go asks to be built with. Go
# does not use LLVM, so it is built and recorded apart from it, in build/toolchain/install/go.json. See
# toolchain/README.md#go.
GO_VERSION = "1.27.5"
GO_SOURCE_URL = f"https://go.dev/dl/go{GO_VERSION}.src.tar.gz"
GO_SOURCE_SHA256 = "72b8bac669666b1a72706f0703babf8936f316183afd4cdc479adb2a59b34779"
GO_BOOTSTRAP_SHA256 = {
    "darwin-arm64": "fc3e42ad253316ca380b8c79650e5949a2070035240bcba14020400eef19d2b0",
    "darwin-amd64": "830cfc7aa9cac957f03908131bee2a0e0e5d5b22f1596e2b5dcdd8740e1ee597",
    "linux-arm64": "6646f0fca41f88090aef3ebbfc2b93a80b33c329f16f8a140302809eea0ebbdb",
    "linux-amd64": "174b28eaedab04ef98bf14ee72d24122d14f66fcde618c76028b61d9f88fff91",
}
GO_PATCHES = os.path.join(ROOT, "toolchain", "patches", "go")
GO_SOURCE = os.path.join(WORK, "go-src")
GO_SOURCE_STAMP = os.path.join(WORK, "go-source.json")
GO_BOOTSTRAP = os.path.join(WORK, "go-bootstrap")
GO_INSTALL = os.path.join(INSTALL, "go")
GO_INSTALL_STAMP = os.path.join(INSTALL, "go.json")

# golang.org/x/sys, which most Go programs reach the C library through, from the submodule at a release with
# DesktopOS's files as a patch series, toolchain/patches/x-sys, applied with git am to a worktree of it at
# build/toolchain/x-sys-src, as the libc crate's are. The SDK exports it as share/go/x-sys. See
# toolchain/README.md#golangorgxsys.
X_SYS = os.path.join(ROOT, "external", "go-sys")
X_SYS_PATCHES = os.path.join(ROOT, "toolchain", "patches", "x-sys")
X_SYS_SOURCE = os.path.join(WORK, "x-sys-src")
X_SYS_SOURCE_STAMP = os.path.join(WORK, "x-sys-source.json")

# What make.bash leaves in the source tree, which Go's repository ignores in a .gitignore its release archives lack.
GO_UNTRACKED = [
    "/bin/",
    "/pkg/",
    "/src/cmd/cgo/zdefaultcc.go",
    "/src/cmd/dist/dist",
    "/src/cmd/go/internal/cfg/zdefaultcc.go",
    "/src/cmd/internal/objabi/zbootstrap.go",
    "/src/go/build/zcgo.go",
    "/src/internal/buildcfg/zbootstrap.go",
    "/src/internal/runtime/sys/zversion.go",
    "/src/time/tzdata/zzipdata.go",
]

# Who commits the patches git am applies. The repositories are inside this one's build/toolchain, and git must not look
# further up for them.
GIT_ENVIRONMENT = {
    "GIT_CEILING_DIRECTORIES": WORK,
    "GIT_COMMITTER_NAME": "toolchain.py",
    "GIT_COMMITTER_EMAIL": "toolchain@desktopos",
}

# A patch `save` writes holds its commit's subject, message and diff, and not its author, its date or its place in the
# series, so adding a patch changes no other. Such a patch is committed as toolchain.py's at a fixed date, so the same
# patch makes the same commit; one with the headers git format-patch writes is committed as they say.
PATCH_HEADER = b"From: toolchain.py <toolchain@desktopos>\nDate: Sat, 1 Jan 2000 00:00:00 +0000\n"

# The system's targets, which the patches add. The build machine's is built too, for build scripts and proc macros.
RUST_TARGETS = ["x86_64-unknown-desktopos", "aarch64-unknown-desktopos"]

# Left out of the extracted source: Rust's copy of LLVM, since rustc links the LLVM built above, and the test suite,
# but for the examples the compiler's documentation of its attributes includes.
RUST_SOURCE_EXCLUDES = ["src/llvm-project", "tests"]
RUST_SOURCE_KEPT = ["tests/ui/attributes/doc_examples"]

# The standard library's source, installed as lib/rustlib/src/rust/library, where builds that compile the standard
# library themselves look for it, as Chromium's does: the workspace, its vendored crates, and the libc crate with
# DesktopOS's module in place of the link to it. Rust's own rust-src component would vendor the crates again, and
# carries libunwind from Rust's copy of LLVM, which is not extracted. These are left out of it, as rust-src leaves
# them out.
RUST_LIBRARY_SOURCE = os.path.join(INSTALL, "lib", "rustlib", "src", "rust", "library")
RUST_LIBRARY_SOURCE_EXCLUDES = ["backtrace/crates"]

# Left out of the extracted source's git repository, which exists to apply and export the patches: the vendored crates
# are most of its size, and a crate is changed by a [patch] in the workspace that uses it, not in place, since cargo
# checks vendored crates against their recorded checksums.
RUST_UNTRACKED = ["/vendor/", "/library/libc"]

# The bootstrap configuration, apart from the paths it names. Two stages, as Rust's own releases are built: the
# previous release builds a compiler, which builds the compiler that is installed. Its libraries are rustc-dev, which
# programs that drive the compiler link, Crubit's among them; the compiler that reads them must be the one that wrote
# them, so they come from the stage the installed compiler was built by. Cargo is the other tool.
RUST_SETTINGS = {
    "build": {
        "description": "DesktopOS",
        "submodules": False,
        "locked-deps": True,
        "vendor": True,
        "extended": True,
        "tools": ["cargo", "rustc-dev"],
        "docs": False,
        "build-stage": 2,
        "install-stage": 2,
        "optimized-compiler-builtins": False,
        "profiler": False,
        "sanitizers": False,
    },
    "llvm": {"download-ci-llvm": False},
    "rust": {
        "channel": "stable",
        "codegen-backends": ["llvm"],
        "llvm-tools": False,
        "lld": False,
        "jemalloc": False,
        "deny-warnings": False,
        # The standard library's file names, in its panics and debug data, as /rustc/<commit>/library/..., as Rust's
        # own releases give them, rather than the directory this machine extracted the source to.
        "remap-debuginfo": True,
    },
    "target": {"llvm-libunwind": "no"},
}


def run(command: list[str], check: bool = True, **options) -> subprocess.CompletedProcess:
    return subprocess.run(command, check=check, **options)


def git_output(*arguments: str, cwd: str = LLVM_PROJECT) -> str:
    return subprocess.run(["git", *arguments], cwd=cwd, check=True, capture_output=True, text=True).stdout.strip()


def apply_patch(git: list[str], patch: str, environment: dict[str, str], *options: str) -> None:
    """Commits one patch file with git am."""
    with open(patch, "rb") as source:
        mail = source.read()
    command = [*git, "am", "--quiet", "--whitespace=nowarn", *options]
    if mail.startswith(b"From "):
        run([*command, patch], env=environment)
    else:
        run([*command, "--keep"], input=PATCH_HEADER + mail, env=environment)


def without_identity(mail: bytes) -> bytes:
    """A patch git format-patch wrote, without the mbox line it starts with and its From and Date headers."""
    header, separator, rest = mail.partition(b"\n\n")
    kept, dropping = [], False
    for index, line in enumerate(header.split(b"\n")):
        if line[:1] in (b" ", b"\t"):
            if not dropping:
                kept.append(line)
            continue
        dropping = (index == 0 and line.startswith(b"From ")) or line.startswith((b"From:", b"Date:"))
        if not dropping:
            kept.append(line)
    return b"\n".join(kept) + separator + rest


def patch_series(name: str) -> tuple[str, str, str]:
    """A patch series `save` writes: the worktree it is committed in, the revision its commits follow there, and its
    directory."""
    if name == "llvm":
        return SOURCE, git_output("rev-parse", "HEAD"), PATCHES
    if name == "lldb":
        return LLDB_SOURCE, COMPILER_PATCHED, LLDB_PATCHES
    if name == "rust":
        return RUST_SOURCE, "upstream", RUST_PATCHES
    if name == "libc":
        return LIBC_SOURCE, git_output("rev-parse", "HEAD", cwd=LIBC), LIBC_PATCHES
    if name == "go":
        return GO_SOURCE, "upstream", GO_PATCHES
    return X_SYS_SOURCE, git_output("rev-parse", "HEAD", cwd=X_SYS), X_SYS_PATCHES


def save_patches(name: str) -> None:
    """Writes the commits in a series' worktree back over its patch files, which it replaces, so reordering, squashing
    and dropping commits there carry over."""
    source, base, directory = patch_series(name)
    if not os.path.isdir(source):
        raise SystemExit(f"{os.path.relpath(source, ROOT)} does not exist; `tools/toolchain.py build` makes it")
    environment = {**os.environ, **GIT_ENVIRONMENT}
    git = ["git", "-C", source]
    if run([*git, "status", "--porcelain"], env=environment, capture_output=True, text=True).stdout.strip():
        raise SystemExit(f"{os.path.relpath(source, ROOT)} has uncommitted changes; commit them first")
    for old in patches_in(directory):
        os.remove(old)
    os.makedirs(directory, exist_ok=True)
    export = ["format-patch", "--quiet", "--zero-commit", "--no-signature", "--keep-subject", "-o", directory, base]
    run([*git, *export], env=environment)
    written = patches_in(directory)
    for patch in written:
        with open(patch, "rb") as source_file:
            mail = source_file.read()
        with open(patch, "wb") as output:
            output.write(without_identity(mail))
    print(f"Wrote {len(written)} patch(es) to {os.path.relpath(directory, ROOT)}")


def patch_files() -> list[str]:
    return patches_in(PATCHES)


def source_identity() -> dict[str, str]:
    """The submodule revision and the patches applied to it: what the compiler has to be rebuilt from."""
    return {
        "llvm-project": git_output("rev-parse", "HEAD"),
        "patches": digest_files(patch_files()),
        "sparse": hashlib.sha256("\n".join(SPARSE_PATTERNS).encode()).hexdigest(),
    }


def lldb_source_identity() -> dict[str, str]:
    """What build/toolchain/lldb-src is prepared from: the compiler's source and the debugger's patches."""
    return {
        "llvm-project": git_output("rev-parse", "HEAD"),
        "patches": digest_files(patch_files()),
        "lldb-patches": digest_files(patches_in(LLDB_PATCHES)),
        "sparse": hashlib.sha256("\n".join(LLDB_SPARSE_PATTERNS).encode()).hexdigest(),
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
    """Make build/toolchain/src the submodule's revision with the compiler's patches committed on it, if it is not
    already."""
    prepare_worktree(SOURCE, SOURCE_STAMP, source_identity(), SPARSE_PATTERNS, [patch_files()])


def prepare_lldb_source() -> None:
    """Make build/toolchain/lldb-src the submodule's revision with the compiler's patches and then the debugger's
    committed on it, if it is not already."""
    prepare_worktree(
        LLDB_SOURCE,
        LLDB_SOURCE_STAMP,
        lldb_source_identity(),
        LLDB_SPARSE_PATTERNS,
        [patch_files(), patches_in(LLDB_PATCHES)],
        marks=[COMPILER_PATCHED],
    )


def prepare_worktree(
    path: str, stamp: str, wanted: dict[str, str], patterns: list[str], series: list[list[str]], marks: list[str] = ()
) -> None:
    """Make `path` a sparse worktree of the submodule's revision with each series of patches committed on it in turn,
    unless `stamp` already records `wanted`. After each series but the last, the matching ref of `marks` is set to its
    last commit.

    A change to a patch is committed in the worktree and the commits exported again. Files the patches leave as they
    were keep their modification times, so the build recompiles only what the changed patches reach."""
    if read_json(stamp) == wanted and os.path.isdir(path):
        return

    os.makedirs(WORK, exist_ok=True)
    refuse_to_discard(path)
    environment = {**os.environ, **GIT_ENVIRONMENT}
    if not os.path.isdir(path):
        # A worktree left registered by a deleted directory would refuse the add.
        run(["git", "worktree", "prune"], cwd=LLVM_PROJECT)
        run(["git", "worktree", "add", "--no-checkout", "--detach", path, wanted["llvm-project"]], cwd=LLVM_PROJECT)
    previous = read_json(stamp) or {}
    kept = patched_file_times(path, previous.get("llvm-project"))

    git = ["git", "-C", path]
    run([*git, "am", "--abort"], env=environment, stderr=subprocess.DEVNULL, check=False)
    # Set every time, since the patterns are part of what the stamp compares. Setting them also updates the checkout.
    run([*git, "sparse-checkout", "set", "--no-cone", *patterns], env=environment)

    # Forced, so files earlier patches changed go back to the revision's, and cleaned, so files they added are gone and
    # the patches can add them again.
    run([*git, "checkout", "--quiet", "--force", "--detach", wanted["llvm-project"]], env=environment)
    run([*git, "clean", "--force", "-d", "--quiet"], env=environment)

    # Committed with the patches' own dates, so the same patches make the same commits: LLVM's build records the
    # worktree's HEAD in its version, and a new commit for an unchanged patch would relink clang.
    for index, patches in enumerate(series):
        for patch in patches:
            print("Applying " + os.path.relpath(patch, ROOT), flush=True)
            apply_patch(git, patch, environment, "--committer-date-is-author-date")
        if index < len(marks):
            run([*git, "update-ref", marks[index], "HEAD"], env=environment)

    restore_file_times(path, kept)
    write_json(stamp, wanted)


def file_digest(path: str) -> str:
    with open(path, "rb") as source:
        return hashlib.sha256(source.read()).hexdigest()


def patched_file_times(worktree: str, revision: str | None) -> dict[str, tuple[str, int]]:
    """The content digest and modification time of each file in `worktree` that differs from `revision`, the one it
    was last prepared from: what applying the patches again rewrites."""
    if not revision or not os.path.isdir(worktree):
        return {}
    environment = {**os.environ, **GIT_ENVIRONMENT}
    git = ["git", "-C", worktree]
    changed = subprocess.run(
        [*git, "diff", "--name-only", "-z", revision], env=environment, capture_output=True, text=True
    ).stdout.split("\0")
    added = subprocess.run(
        [*git, "ls-files", "--others", "--exclude-standard", "-z"], env=environment, capture_output=True, text=True
    ).stdout.split("\0")
    times = {}
    for name in changed + added:
        path = os.path.join(worktree, name)
        if name and os.path.isfile(path):
            times[name] = (file_digest(path), os.stat(path).st_mtime_ns)
    return times


def restore_file_times(worktree: str, times: dict[str, tuple[str, int]]) -> None:
    """Gives each file whose content is what it was before the patches were applied again its earlier time."""
    for name, (digest, modified) in times.items():
        path = os.path.join(worktree, name)
        if os.path.isfile(path) and file_digest(path) == digest:
            os.utime(path, ns=(os.stat(path).st_atime_ns, modified))


def configured_in(directory: str) -> str | None:
    """Where the CMake build in `directory` was configured, which CMake records and will not build anywhere else."""
    try:
        with open(os.path.join(directory, "CMakeCache.txt"), encoding="utf-8") as cache:
            for line in cache:
                if line.startswith("CMAKE_CACHEFILE_DIR:INTERNAL="):
                    return line.split("=", 1)[1].strip()
    except OSError:
        pass
    return None


def discard_if_moved(directory: str, made_in: str | None) -> None:
    """Removes a build directory made under another path, such as one moved with the checkout or from where an earlier
    layout kept it. CMake refuses one, and Rust's bootstrap and the libraries it links name their absolute paths, so it
    is built again from nothing."""
    if made_in and os.path.isdir(directory) and os.path.realpath(made_in) != os.path.realpath(directory):
        print(f"{os.path.relpath(directory, ROOT)} was made in {made_in}; building it again.", flush=True)
        shutil.rmtree(directory)


def host_definitions(directory: str) -> dict[str, str]:
    """What configuring LLVM's projects in `directory` takes from the build machine: how many links its memory allows
    at once, and on Linux, clang and lld where they are installed, which build them faster than GCC and GNU ld. None
    of it is part of the toolchain's identity: the source and the recorded configuration decide what the tools do. A
    build directory made from nothing also has ccache in front of the compiler, where it is installed; one that exists
    keeps how it runs the compiler, since a change to that compiles all of LLVM again."""
    definitions = {"LLVM_PARALLEL_LINK_JOBS": str(parallelism.jobs(LINK_MEMORY_GB, reserved_gb=0))}
    if sys.platform != "darwin" and shutil.which("clang") and shutil.which("clang++"):
        definitions["CMAKE_C_COMPILER"] = "clang"
        definitions["CMAKE_CXX_COMPILER"] = "clang++"
        if shutil.which("ld.lld"):
            definitions["LLVM_USE_LINKER"] = "lld"
    if not os.path.exists(os.path.join(directory, "CMakeCache.txt")):
        definitions.update(compilercache.cmake_definitions())
    return definitions


def configure() -> None:
    discard_if_moved(BUILD, configured_in(BUILD))
    command = ["cmake", "-G", "Ninja", "-S", os.path.join(SOURCE, "llvm"), "-B", BUILD]
    command += ["-D" + name + "=" + value for name, value in {**CMAKE_DEFINITIONS, **host_definitions(BUILD)}.items()]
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
    # Not installed: rustc links these from the build directory, through its llvm-config.
    run([*command, "llvm-config", "llvm-libraries"])

    write_json(INSTALL_STAMP, built_from)
    print("Installed in " + os.path.relpath(bin_directory(), ROOT))


def patches_in(directory: str) -> list[str]:
    if not os.path.isdir(directory):
        return []
    return sorted(os.path.join(directory, name) for name in os.listdir(directory) if name.endswith(".patch"))


def rust_patch_files() -> list[str]:
    return patches_in(RUST_PATCHES)


def digest_files(paths: list[str]) -> str:
    digest = hashlib.sha256()
    for path in paths:
        digest.update(os.path.basename(path).encode() + b"\0")
        with open(path, "rb") as source:
            digest.update(source.read())
        digest.update(b"\0")
    return digest.hexdigest()


def rust_source_identity() -> dict[str, str]:
    """The release and the patches applied to it."""
    excluded = json.dumps([RUST_SOURCE_EXCLUDES, RUST_SOURCE_KEPT, RUST_UNTRACKED]).encode()
    return {
        "rust": RUST_VERSION,
        "patches": digest_files(rust_patch_files()),
        "excluded": hashlib.sha256(excluded).hexdigest(),
    }


def rust_identity() -> dict[str, str]:
    """Everything installed Rust depends on: its source, the libc crate its standard library binds the C library
    through, its configuration, and the LLVM it links."""
    configuration = json.dumps([RUST_SETTINGS, RUST_LIBRARY_SOURCE_EXCLUDES], sort_keys=True).encode()
    llvm = json.dumps(read_json(INSTALL_STAMP), sort_keys=True).encode()
    libc = json.dumps(libc_source_identity(), sort_keys=True).encode()
    return {
        **rust_source_identity(),
        "libc": hashlib.sha256(libc).hexdigest(),
        "configuration": hashlib.sha256(configuration).hexdigest(),
        "llvm": hashlib.sha256(llvm).hexdigest(),
    }


def rust_host() -> str:
    """The build machine's Rust target."""
    arch = {"arm64": "aarch64", "aarch64": "aarch64", "x86_64": "x86_64"}[platform.machine()]
    return arch + ("-apple-darwin" if sys.platform == "darwin" else "-unknown-linux-gnu")


def fetch(url: str, sha256: str) -> str:
    """An archive in build/toolchain/downloads, downloaded once and checked against its hash every time."""
    path = os.path.join(DOWNLOADS, os.path.basename(url))
    if not os.path.exists(path):
        os.makedirs(DOWNLOADS, exist_ok=True)
        print("Downloading " + url, flush=True)
        partial = path + ".partial"
        with urllib.request.urlopen(url) as response, open(partial, "wb") as destination:
            shutil.copyfileobj(response, destination)
        os.replace(partial, path)

    digest = hashlib.sha256()
    with open(path, "rb") as source:
        for block in iter(lambda: source.read(1 << 20), b""):
            digest.update(block)
    if digest.hexdigest() != sha256:
        raise SystemExit(f"{path} does not have the expected SHA-256 {sha256}; delete it to download again.")
    return path


def extract_patched(
    archive: str,
    top: str,
    destination: str,
    excludes: list[str],
    untracked: list[str],
    name: str,
    patches: list[str],
    kept: list[str] | None = None,
) -> None:
    """Make `destination` the archive's `top` directory as a git repository whose first commit, tagged `upstream`, is
    the release and whose later commits are the patches, applied with git am, so that a patch is changed by committing
    there and exporting the commits again. `kept` names directories within the excluded ones to extract after all."""
    refuse_to_discard(destination)
    if os.path.exists(destination):
        shutil.rmtree(destination)
    staging = tempfile.mkdtemp(prefix=os.path.basename(destination) + ".", dir=WORK)
    print("Extracting " + os.path.basename(archive), flush=True)
    run(["tar", "-xf", archive, "-C", staging, *("--exclude=" + top + "/" + path for path in excludes)])
    if kept:
        run(["tar", "-xf", archive, "-C", staging, *(top + "/" + path for path in kept)])
    os.replace(os.path.join(staging, top), destination)
    os.rmdir(staging)

    environment = {
        **os.environ,
        **GIT_ENVIRONMENT,
        "GIT_AUTHOR_NAME": "toolchain.py",
        "GIT_AUTHOR_EMAIL": "toolchain@desktopos",
    }
    git = ["git", "-C", destination]
    run([*git, "init", "--quiet"], env=environment)
    with open(os.path.join(destination, ".git", "info", "exclude"), "a", encoding="utf-8") as exclude:
        exclude.write("\n".join(untracked) + "\n")
    run([*git, "add", "--all"], env=environment)
    run([*git, "commit", "--quiet", "--no-verify", "-m", name], env=environment)
    run([*git, "tag", "upstream"], env=environment)
    for patch in patches:
        print("Applying " + os.path.relpath(patch, ROOT), flush=True)
        apply_patch(git, patch, environment)


def prepare_rust_source() -> None:
    """Make build/toolchain/rust-src the release's source with the patches applied, if it is not already. Extracted
    afresh whenever the release or a patch changes, which rebuilds the compiler, as a patch to it would anyway."""
    wanted = rust_source_identity()
    if read_json(RUST_SOURCE_STAMP) == wanted and os.path.isdir(RUST_SOURCE):
        return

    archive = fetch(RUST_SOURCE_URL, RUST_SOURCE_SHA256)
    top = f"rustc-{RUST_VERSION}-src"
    extract_patched(
        archive,
        top,
        RUST_SOURCE,
        RUST_SOURCE_EXCLUDES,
        RUST_UNTRACKED,
        "Rust " + RUST_VERSION,
        rust_patch_files(),
        RUST_SOURCE_KEPT,
    )
    write_json(RUST_SOURCE_STAMP, wanted)


def refuse_to_discard(path: str) -> None:
    """Stops before preparing a patched source tree again would discard changes no patch holds yet.

    Preparing resets the tree to the upstream revision and applies the patch files, so uncommitted changes there, and
    commits not yet exported over the patch files, would be lost."""
    if not os.path.isdir(path):
        return
    status = subprocess.run(
        ["git", "-C", path, "status", "--porcelain"],
        env={**os.environ, **GIT_ENVIRONMENT},
        capture_output=True,
        text=True,
    ).stdout
    if status.strip():
        raise SystemExit(
            f"{os.path.relpath(path, ROOT)} has uncommitted changes, and preparing it again would discard them.\n"
            "Commit them there and save the patches (tools/toolchain.py save), or discard them, and build again."
        )


def libc_source_identity() -> dict[str, str]:
    """The submodule revision and the patches applied to it."""
    return {
        "libc": git_output("rev-parse", "HEAD", cwd=LIBC),
        "patches": digest_files(patches_in(LIBC_PATCHES)),
    }


def prepare_patched_worktree(submodule: str, source: str, stamp: str, patches: str, wanted: dict[str, str]) -> None:
    """Make `source` a worktree of `submodule` at its revision with `patches` committed on it, if it is not already,
    and record `wanted` in `stamp`. A change to a patch is committed there and the commits after the revision exported
    again."""
    if read_json(stamp) == wanted and os.path.isdir(source):
        return

    revision = git_output("rev-parse", "HEAD", cwd=submodule)
    refuse_to_discard(source)
    environment = {**os.environ, **GIT_ENVIRONMENT}
    if not os.path.isdir(source):
        run(["git", "worktree", "prune"], cwd=submodule)
        run(["git", "worktree", "add", "--detach", source, revision], cwd=submodule)
    git = ["git", "-C", source]
    run([*git, "am", "--abort"], env=environment, stderr=subprocess.DEVNULL, check=False)
    run([*git, "checkout", "--quiet", "--force", "--detach", revision], env=environment)
    run([*git, "clean", "--force", "-d", "--quiet"], env=environment)
    for patch in patches_in(patches):
        print("Applying " + os.path.relpath(patch, ROOT), flush=True)
        apply_patch(git, patch, environment)

    write_json(stamp, wanted)


def prepare_libc_source() -> None:
    """Make build/toolchain/libc-src the submodule's revision with the patches committed on it."""
    prepare_patched_worktree(LIBC, LIBC_SOURCE, LIBC_SOURCE_STAMP, LIBC_PATCHES, libc_source_identity())


def x_sys_source_identity() -> dict[str, str]:
    """golang.org/x/sys's revision and the patches applied to it."""
    return {
        "x-sys": git_output("rev-parse", "HEAD", cwd=X_SYS),
        "patches": digest_files(patches_in(X_SYS_PATCHES)),
    }


def prepare_x_sys_source() -> None:
    """Make build/toolchain/x-sys-src golang.org/x/sys's revision with the patches committed on it."""
    prepare_patched_worktree(X_SYS, X_SYS_SOURCE, X_SYS_SOURCE_STAMP, X_SYS_PATCHES, x_sys_source_identity())


def toml_value(value) -> str:
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, list):
        return "[" + ", ".join(toml_value(item) for item in value) + "]"
    return json.dumps(value)


def toml_table(name: str, values: dict) -> str:
    return "[" + name + "]\n" + "".join(key + " = " + toml_value(value) + "\n" for key, value in values.items())


def write_rust_config() -> None:
    """Rust's bootstrap.toml: RUST_SETTINGS with the paths of this checkout."""
    host = rust_host()
    tools = bin_directory()
    build_settings = {
        "build": host,
        "host": [host],
        "target": [host, *RUST_TARGETS],
        "build-dir": RUST_BUILD,
        "python": sys.executable,
        **RUST_SETTINGS["build"],
    }
    target_tools = {
        "cc": os.path.join(tools, "clang"),
        "cxx": os.path.join(tools, "clang++"),
        "ar": os.path.join(tools, "llvm-ar"),
        "ranlib": os.path.join(tools, "llvm-ranlib"),
    }
    text = 'change-id = "ignore"\n\n'
    text += toml_table("llvm", RUST_SETTINGS["llvm"]) + "\n"
    text += toml_table("build", build_settings) + "\n"
    text += toml_table("install", {"prefix": INSTALL, "sysconfdir": "etc"}) + "\n"
    text += toml_table("rust", RUST_SETTINGS["rust"]) + "\n"
    text += toml_table("target." + host, {"llvm-config": os.path.join(BUILD, "bin", "llvm-config")})
    for target in RUST_TARGETS:
        text += "\n" + toml_table("target." + target, {**target_tools, **RUST_SETTINGS["target"]})

    os.makedirs(RUST_BUILD, exist_ok=True)
    with open(RUST_CONFIG, "w", encoding="utf-8") as destination:
        destination.write(text)


def link_libc_into_rust() -> None:
    """The standard library's workspace patches libc to library/libc, a link to build/toolchain/libc-src."""
    link = os.path.join(RUST_SOURCE, "library", "libc")
    target = os.path.relpath(LIBC_SOURCE, os.path.dirname(link))
    if os.path.islink(link) and os.readlink(link) == target:
        return
    if os.path.lexists(link):
        os.remove(link)
    os.symlink(target, link)


def link_rust_objcopy() -> None:
    """rustc strips the build machine's programs, build scripts among them, with rust-objcopy from its own sysroot,
    which Rust's LLVM tools would install. It is the toolchain's llvm-objcopy under that name."""
    directory = os.path.join(INSTALL, "lib", "rustlib", rust_host(), "bin")
    os.makedirs(directory, exist_ok=True)
    link = os.path.join(directory, "rust-objcopy")
    target = os.path.relpath(os.path.join(bin_directory(), "llvm-objcopy"), directory)
    if os.path.lexists(link):
        os.remove(link)
    os.symlink(target, link)


def install_rust_library_source() -> None:
    """Copies the standard library's source to RUST_LIBRARY_SOURCE. See there."""
    source = os.path.join(RUST_SOURCE, "library")
    excluded = {os.path.join(source, path) for path in RUST_LIBRARY_SOURCE_EXCLUDES}

    def ignored(directory: str, names: list[str]) -> set[str]:
        return {name for name in names if name == ".git" or os.path.join(directory, name) in excluded}

    if os.path.exists(RUST_LIBRARY_SOURCE):
        shutil.rmtree(RUST_LIBRARY_SOURCE)
    # The link to the libc crate is followed, so the copy holds the crate itself.
    shutil.copytree(source, RUST_LIBRARY_SOURCE, symlinks=False, ignore=ignored)


def rust_configured_in() -> str | None:
    """The build directory the last bootstrap.toml named, which is where Rust's build was made."""
    try:
        with open(RUST_CONFIG, encoding="utf-8") as config:
            for line in config:
                if line.startswith("build-dir ="):
                    return json.loads(line.split("=", 1)[1])
    except OSError:
        pass
    return None


def build_rust(jobs: int | None) -> None:
    built_from = rust_identity()
    if read_json(RUST_INSTALL_STAMP) == built_from:
        return
    prepare_rust_source()
    link_libc_into_rust()
    discard_if_moved(RUST_BUILD, rust_configured_in())
    write_rust_config()

    command = [sys.executable, os.path.join(RUST_SOURCE, "x.py"), "install", "--config", RUST_CONFIG]
    if jobs:
        command += ["--jobs", str(jobs)]
    run(command, cwd=RUST_SOURCE)
    link_rust_objcopy()
    install_rust_library_source()

    write_json(RUST_INSTALL_STAMP, built_from)
    print("Installed rustc and cargo in " + os.path.relpath(bin_directory(), ROOT))


def go_patch_files() -> list[str]:
    return patches_in(GO_PATCHES)


def go_identity() -> dict[str, str]:
    """What installed Go is built from: the release and the patches applied to it. It uses nothing of LLVM's."""
    return {"go": GO_VERSION, "patches": digest_files(go_patch_files())}


def prepare_go_source() -> None:
    """Make build/toolchain/go-src the release's source with the patches applied, if it is not already."""
    wanted = go_identity()
    if read_json(GO_SOURCE_STAMP) == wanted and os.path.isdir(GO_SOURCE):
        return

    archive = fetch(GO_SOURCE_URL, GO_SOURCE_SHA256)
    extract_patched(archive, "go", GO_SOURCE, [], GO_UNTRACKED, "Go " + GO_VERSION, go_patch_files())
    write_json(GO_SOURCE_STAMP, wanted)


def prepare_go_bootstrap() -> str:
    """The release's own build for this machine, which builds the patched release, extracted once."""
    arch = {"arm64": "arm64", "aarch64": "arm64", "x86_64": "amd64"}.get(platform.machine(), platform.machine())
    host = f"{sys.platform}-{arch}"
    if host not in GO_BOOTSTRAP_SHA256:
        raise SystemExit(f"Go's bootstrap is not pinned for {host}; add it to GO_BOOTSTRAP_SHA256.")
    try:
        with open(os.path.join(GO_BOOTSTRAP, "VERSION"), encoding="utf-8") as version:
            if version.readline().strip() == "go" + GO_VERSION:
                return GO_BOOTSTRAP
    except OSError:
        pass

    archive = fetch(f"https://go.dev/dl/go{GO_VERSION}.{host}.tar.gz", GO_BOOTSTRAP_SHA256[host])
    if os.path.exists(GO_BOOTSTRAP):
        shutil.rmtree(GO_BOOTSTRAP)
    staging = tempfile.mkdtemp(prefix="go-bootstrap.", dir=WORK)
    run(["tar", "-xf", archive, "-C", staging])
    os.replace(os.path.join(staging, "go"), GO_BOOTSTRAP)
    os.rmdir(staging)
    return GO_BOOTSTRAP


def go_build_environment() -> dict[str, str]:
    """The environment make.bash runs in: none of the caller's Go settings, which would reach the toolchain's defaults,
    and a build cache of its own."""
    environment = {
        name: value
        for name, value in os.environ.items()
        if not (name.startswith("GO") or name.startswith("CGO_") or name in ("CC", "CXX"))
    }
    environment["GOROOT_BOOTSTRAP"] = prepare_go_bootstrap()
    environment["GOTOOLCHAIN"] = "local"
    environment["GOCACHE"] = os.path.join(WORK, "go-cache")
    return environment


def build_go() -> None:
    prepare_x_sys_source()
    built_from = go_identity()
    if read_json(GO_INSTALL_STAMP) == built_from and os.path.isdir(GO_INSTALL):
        return
    prepare_go_source()
    run(["bash", "make.bash", "--no-banner"], cwd=os.path.join(GO_SOURCE, "src"), env=go_build_environment())

    if os.path.exists(GO_INSTALL):
        shutil.rmtree(GO_INSTALL)
    shutil.copytree(GO_SOURCE, GO_INSTALL, symlinks=True, ignore=shutil.ignore_patterns(".git"))
    write_json(GO_INSTALL_STAMP, built_from)
    print("Installed Go in " + os.path.relpath(GO_INSTALL, ROOT))


def go_stale_reason() -> str | None:
    """Why installed Go does not match what it would be built from now, or None if it does."""
    installed = read_json(GO_INSTALL_STAMP)
    if installed is None or not os.path.isdir(GO_INSTALL):
        return "Go is not installed in " + os.path.relpath(GO_INSTALL, ROOT) + "."
    if installed.get("go") != GO_VERSION:
        return "Go {} is installed, and tools/toolchain.py builds {}.".format(installed.get("go", "?"), GO_VERSION)
    if installed.get("patches") != go_identity()["patches"]:
        return "toolchain/patches/go changed since Go was built."
    if read_json(X_SYS_SOURCE_STAMP) != x_sys_source_identity() or not os.path.isdir(X_SYS_SOURCE):
        return "golang.org/x/sys or toolchain/patches/x-sys changed since build/toolchain/x-sys-src was prepared."
    return None


def lldb_host_identity() -> dict[str, str]:
    """What build/toolchain/lldb-host's lldb is built from: the debugger's source and the compiler's libraries."""
    configuration = json.dumps(LLDB_HOST_DEFINITIONS, sort_keys=True).encode()
    return {
        "lldb-source": json.dumps(lldb_source_identity(), sort_keys=True),
        "toolchain": json.dumps(read_json(INSTALL_STAMP), sort_keys=True),
        "configuration": hashlib.sha256(configuration).hexdigest(),
    }


def build_lldb_host(jobs: int | None) -> None:
    """Builds lldb for this machine in build/toolchain/lldb-host. See LLDB_HOST_DEFINITIONS."""
    reason = stale_reason()
    if reason:
        raise SystemExit(reason + "\nlldb links the compiler's libraries. Build them with:  tools/toolchain.py build")
    built_from = lldb_host_identity()
    prepare_lldb_source()

    # Configured again from nothing when the configuration changes, since CMake keeps what it found in its cache.
    cmake = os.path.join(LLDB_HOST, "cmake")
    discard_if_moved(cmake, configured_in(cmake))
    configuration = built_from["configuration"]
    marker = os.path.join(cmake, "configuration")
    configured = None
    if os.path.exists(marker):
        with open(marker, encoding="utf-8") as source:
            configured = source.read()
    if configured != configuration or not os.path.exists(os.path.join(cmake, "build.ninja")):
        if os.path.exists(cmake):
            shutil.rmtree(cmake)
        definitions = {
            **LLDB_HOST_DEFINITIONS,
            **host_definitions(cmake),
            # clang's own headers, which the expression parser includes, from the compiler's build.
            "LLDB_EXTERNAL_CLANG_RESOURCE_DIR": os.path.join(BUILD, "lib", "clang", llvm_version().split(".")[0]),
        }
        command = ["cmake", "-G", "Ninja", "-S", os.path.join(LLDB_SOURCE, "lldb"), "-B", cmake]
        run(command + ["-D" + name + "=" + value for name, value in definitions.items()])
        with open(marker, "w", encoding="utf-8") as destination:
            destination.write(configuration)

    command = ["ninja", "-C", cmake]
    if jobs:
        command += ["-j", str(jobs)]
    run([*command, "lldb"])
    write_json(LLDB_HOST_STAMP, built_from)
    print("Built " + os.path.relpath(lldb_host_program(), ROOT))


def lldb_host_program() -> str:
    return os.path.join(LLDB_HOST, "cmake", "bin", "lldb")


def lldb_host_stale_reason() -> str | None:
    """Why build/toolchain/lldb-host's lldb is not what `lldb` would build now, or None if it is current."""
    built = read_json(LLDB_HOST_STAMP)
    if built is None or not os.path.exists(lldb_host_program()):
        return "lldb for this machine has not been built."
    # It finds clang's headers, which its expression parser includes, by the absolute path it was configured with.
    made_in = configured_in(os.path.join(LLDB_HOST, "cmake"))
    if made_in and os.path.realpath(made_in) != os.path.realpath(os.path.join(LLDB_HOST, "cmake")):
        return f"lldb for this machine was built in {made_in}, and the toolchain has moved since."
    wanted = lldb_host_identity()
    if built.get("lldb-source") != wanted["lldb-source"]:
        return "The debugger's source changed since lldb for this machine was built."
    if built != wanted:
        return "The toolchain or the configuration changed since lldb for this machine was built."
    return None


def bindgen_identity() -> dict[str, str]:
    """What the installed bindgen and libclang are built from: the compiler's build, and Rust, which builds bindgen."""
    return {
        "bindgen": BINDGEN_VERSION,
        "toolchain": json.dumps(read_json(INSTALL_STAMP), sort_keys=True),
        "rust": json.dumps(read_json(RUST_INSTALL_STAMP), sort_keys=True),
    }


def build_bindgen(jobs: int | None) -> None:
    """Builds libclang and bindgen and installs them beside rustc. See BINDGEN_VERSION."""
    reason = stale_reason() or rust_stale_reason()
    if reason:
        raise SystemExit(
            reason + "\nbindgen needs the compiler's build and Rust. Build them with:  tools/toolchain.py build"
        )
    built_from = bindgen_identity()
    if read_json(BINDGEN_STAMP) == built_from:
        return

    command = ["ninja", "-C", BUILD]
    if jobs:
        command += ["-j", str(jobs)]
    run([*command, "libclang"])
    library = os.path.join(INSTALL, "lib", LIBCLANG)
    if os.path.lexists(library):
        os.remove(library)
    # Resolved, since the build's is a link to the versioned file beside it.
    shutil.copyfile(os.path.realpath(os.path.join(BUILD, "lib", LIBCLANG)), library)

    # bindgen loads libclang when it runs, from LIBCLANG_PATH, which Chromium's build sets to lib/.
    command = [os.path.join(bin_directory(), "cargo"), "install", "bindgen-cli", "--version", "=" + BINDGEN_VERSION]
    command += ["--locked", "--root", BINDGEN_BUILD, "--target-dir", os.path.join(BINDGEN_BUILD, "target")]
    if jobs:
        command += ["--jobs", str(jobs)]
    environment = dict(os.environ, RUSTC=os.path.join(bin_directory(), "rustc"))
    run(command, env=environment)
    program = os.path.join(bin_directory(), "bindgen")
    shutil.copyfile(os.path.join(BINDGEN_BUILD, "bin", "bindgen"), program)
    os.chmod(program, 0o755)

    write_json(BINDGEN_STAMP, built_from)
    print("Installed bindgen and libclang in " + os.path.relpath(INSTALL, ROOT))


def bindgen_stale_reason() -> str | None:
    """Why the installed bindgen and libclang are not what `bindgen` would build now, or None if they are current."""
    built = read_json(BINDGEN_STAMP)
    if built is None or not os.path.exists(os.path.join(bin_directory(), "bindgen")):
        return "bindgen has not been built."
    if built != bindgen_identity():
        return "The compiler, Rust or the bindgen release changed since bindgen was built."
    return None


def capnp_identity() -> dict[str, str]:
    """What build/toolchain/capnp is built from."""
    configuration = json.dumps(CAPNP_DEFINITIONS, sort_keys=True).encode()
    return {
        "capnproto": git_output("rev-parse", "HEAD", cwd=CAPNP),
        "configuration": hashlib.sha256(configuration).hexdigest(),
    }


def host_has_capnp() -> bool:
    """Whether the capnp on PATH is the version of external/capnproto."""
    command = [sys.executable, os.path.join(ROOT, "tools", "check-capnp.py"), "--tool", "capnp", "--root", CAPNP]
    return subprocess.run(command, capture_output=True).returncode == 0


def build_capnp(jobs: int | None) -> None:
    """Builds the Cap'n Proto compiler and its C++ plugin from external/capnproto, unless they are current."""
    built_from = capnp_identity()
    if read_json(CAPNP_STAMP) == built_from:
        return
    discard_if_moved(CAPNP_BUILD, configured_in(CAPNP_BUILD))
    command = ["cmake", "-G", "Ninja", "-S", CAPNP, "-B", CAPNP_BUILD, "-DCMAKE_INSTALL_PREFIX=" + CAPNP_INSTALL]
    run(command + ["-D" + name + "=" + value for name, value in CAPNP_DEFINITIONS.items()])
    if os.path.exists(CAPNP_INSTALL):
        shutil.rmtree(CAPNP_INSTALL)
    command = ["ninja", "-C", CAPNP_BUILD]
    if jobs:
        command += ["-j", str(jobs)]
    run([*command, "install"])
    write_json(CAPNP_STAMP, built_from)
    print("Installed capnp in " + os.path.relpath(os.path.join(CAPNP_INSTALL, "bin"), ROOT))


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


def crates_identity() -> dict[str, str]:
    """The lock files whose crates are vendored, and the libc crate placed among them."""
    locks = {package: digest_files([os.path.join(ROOT, package, "Cargo.lock")]) for package in CARGO_PACKAGES}
    return {**locks, "libc": json.dumps(libc_source_identity(), sort_keys=True)}


def vendor_crates() -> None:
    """Vendors the crates.io dependencies of CARGO_PACKAGES into build/toolchain/crates, if the locks changed."""
    wanted = crates_identity()
    if read_json(CRATES_STAMP) == wanted and os.path.isdir(CRATES):
        return
    command = [os.path.join(bin_directory(), "cargo"), "vendor", "--locked", "--versioned-dirs", "--quiet"]
    manifests = [os.path.join(ROOT, package, "Cargo.toml") for package in CARGO_PACKAGES]
    command += ["--manifest-path", manifests[0]]
    for manifest in manifests[1:]:
        command += ["--sync", manifest]
    if os.path.exists(CRATES):
        shutil.rmtree(CRATES)
    environment = {**os.environ, "RUSTC": os.path.join(bin_directory(), "rustc")}
    run([*command, CRATES], stdout=subprocess.DEVNULL, env=environment)

    for name in sorted(os.listdir(CRATES)):
        if re.fullmatch(r"libc-\d+\.\d+\.\d+", name):
            replace_libc(os.path.join(CRATES, name), LIBC_SOURCE)
    write_json(CRATES_STAMP, wanted)


def replace_libc(vendored: str, source: str) -> None:
    """Replaces a vendored release of the libc crate with `source`, the crate with DesktopOS's module, keeping the
    vendored release's version and package checksum so the lock file naming it still holds. Cargo resolves a
    vendored build against the vendored crates and applies no [patch] to them, so this is how such a build gets
    DesktopOS's libc. The files go unchecked."""
    with open(os.path.join(vendored, ".cargo-checksum.json"), encoding="utf-8") as checksums:
        package = json.load(checksums).get("package")
    with open(os.path.join(vendored, "Cargo.toml"), encoding="utf-8") as manifest:
        version = re.search(r'^version = "([^"]+)"', manifest.read(), re.M).group(1)
    shutil.rmtree(vendored)
    ignored = shutil.ignore_patterns(".git", "target", "libc-test", "ctest", "ci", "tests")
    shutil.copytree(source, vendored, ignore=ignored)
    path = os.path.join(vendored, "Cargo.toml")
    with open(path, encoding="utf-8") as manifest:
        text = re.sub(r'^version = "[^"]+"', f'version = "{version}"', manifest.read(), count=1, flags=re.M)
    with open(path, "w", encoding="utf-8") as manifest:
        manifest.write(text)
    write_json(os.path.join(vendored, ".cargo-checksum.json"), {"files": {}, "package": package})


def crates_stale_reason() -> str | None:
    """Why build/toolchain/crates does not hold the crates the tree's cargo packages lock, or None if it does."""
    if read_json(CRATES_STAMP) != crates_identity() or not os.path.isdir(CRATES):
        return "The crates the tree's cargo packages use are not vendored for their current Cargo.lock files."
    return None


def rust_stale_reason() -> str | None:
    """Why installed Rust does not match what it would be built from now, or None if it does."""
    installed = read_json(RUST_INSTALL_STAMP)
    if installed is None:
        return "Rust is not installed in " + os.path.relpath(INSTALL, ROOT) + "."

    wanted = rust_identity()
    if installed.get("rust") != wanted["rust"]:
        return "Rust {} is installed, and tools/toolchain.py builds {}.".format(
            installed.get("rust", "?"), RUST_VERSION
        )
    if installed.get("patches") != wanted["patches"]:
        return "toolchain/patches/rust changed since Rust was built."
    if installed.get("llvm") != wanted["llvm"]:
        return "The LLVM toolchain was rebuilt since Rust was built against it."
    if installed.get("configuration") != wanted["configuration"] or installed.get("excluded") != wanted["excluded"]:
        return "tools/toolchain.py's Rust configuration changed since Rust was built."
    return None


def stale_reason() -> str | None:
    """Why the installed toolchain does not match what it would be built from now, or None if it does."""
    installed = read_json(INSTALL_STAMP)
    if installed is None:
        reason = "No toolchain is installed in " + os.path.relpath(INSTALL, ROOT) + "."
        if os.path.isdir(os.path.join(ROOT, "build-toolchain")):
            reason += (
                " build-toolchain/ is where it used to be; move it rather than building again:\n"
                "  mkdir -p build && mv build-toolchain build/toolchain\n"
                "  git -C external/llvm-project worktree repair\n"
                "      $PWD/build/toolchain/src $PWD/build/toolchain/lldb-src\n"
                "  git -C external/rust-libc worktree repair $PWD/build/toolchain/libc-src"
            )
        return reason

    wanted = identity()
    if installed.get("llvm-project") != wanted["llvm-project"]:
        return "The toolchain was built from llvm-project {}, and the submodule is at {}.".format(
            installed.get("llvm-project", "?")[:12], wanted["llvm-project"][:12]
        )
    if installed.get("patches") != wanted["patches"]:
        return "toolchain/patches/llvm changed since the toolchain was built."
    if installed.get("configuration") != wanted["configuration"]:
        return "tools/toolchain.py's configuration changed since the toolchain was built."
    return None


def lldb_stale_reason() -> str | None:
    """Why build/toolchain/lldb-src does not match the submodule and the patches, or None if it does."""
    prepared = read_json(LLDB_SOURCE_STAMP)
    if prepared is None or not os.path.isdir(LLDB_SOURCE):
        return os.path.relpath(LLDB_SOURCE, ROOT) + " has not been prepared."
    wanted = lldb_source_identity()
    if prepared.get("lldb-patches") != wanted["lldb-patches"]:
        return "toolchain/patches/lldb changed since " + os.path.relpath(LLDB_SOURCE, ROOT) + " was prepared."
    if prepared != wanted:
        return (
            "The submodule or the compiler's patches changed since "
            + os.path.relpath(LLDB_SOURCE, ROOT)
            + (" was prepared.")
        )
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    build_command = commands.add_parser("build", help="build and install the toolchain")
    build_command.add_argument("--jobs", type=int, help="compile jobs (ninja's default otherwise)")
    check_command = commands.add_parser("check", help="exit non-zero if the installed toolchain is stale")
    check_command.add_argument("--rust", action="store_true", help="check rustc and cargo instead")
    check_command.add_argument(
        "--lldb", action="store_true", help="check the debugger's source, build/toolchain/lldb-src, instead"
    )
    check_command.add_argument("--bindgen", action="store_true", help="check bindgen and libclang instead")
    check_command.add_argument("--go", action="store_true", help="check Go instead")
    commands.add_parser("prepare", help="apply the patches to the worktrees and Go's source, building nothing")
    commands.add_parser("go", help="build and install Go alone, and prepare golang.org/x/sys")
    commands.add_parser("bin", help="print the directory the tools are installed in")
    lldb_command = commands.add_parser("lldb", help="build lldb for this machine from the debugger's source")
    lldb_command.add_argument("--jobs", type=int, help="compile jobs (ninja's default otherwise)")
    bindgen_command = commands.add_parser("bindgen", help="build libclang and bindgen, installed beside rustc")
    bindgen_command.add_argument("--jobs", type=int, help="compile jobs (ninja's default otherwise)")
    capnp_command = commands.add_parser("capnp", help="build the Cap'n Proto compiler from external/capnproto")
    capnp_command.add_argument("--jobs", type=int, help="compile jobs (ninja's default otherwise)")
    save_command = commands.add_parser("save", help="write a worktree's commits back over its patch files")
    save_command.add_argument("series", choices=("llvm", "lldb", "rust", "libc", "go", "x-sys"))
    options = parser.parse_args()

    if options.command == "save":
        save_patches(options.series)
        return 0

    if options.command == "build":
        for tool in ("cmake", "ninja"):
            if not shutil.which(tool):
                print(tool + " was not found. README.md#build-it lists what to install.", file=sys.stderr)
                return 1
        if not host_has_capnp():
            build_capnp(options.jobs)
        build(options.jobs)
        prepare_lldb_source()
        prepare_libc_source()
        build_rust(options.jobs)
        vendor_crates()
        build_go()
        return 0

    if options.command == "go":
        build_go()
        return 0

    if options.command == "lldb":
        build_lldb_host(options.jobs)
        return 0

    if options.command == "bindgen":
        build_bindgen(options.jobs)
        return 0

    if options.command == "capnp":
        build_capnp(options.jobs)
        return 0

    if options.command == "prepare":
        prepare_source()
        prepare_lldb_source()
        prepare_go_source()
        prepare_x_sys_source()
        return 0

    if options.command == "check":
        if options.go:
            reason = go_stale_reason()
            if reason:
                print(reason + "\nBuild it with:  tools/toolchain.py go", file=sys.stderr)
                return 1
            return 0
        if options.bindgen:
            reason = bindgen_stale_reason()
            if reason:
                print(reason + "\nBuild it with:  tools/toolchain.py bindgen", file=sys.stderr)
                return 1
            return 0
        if options.lldb:
            reason = lldb_stale_reason()
            if reason:
                print(reason + "\nPrepare it with:  tools/toolchain.py prepare", file=sys.stderr)
                return 1
            return 0
        reason = (rust_stale_reason() or crates_stale_reason()) if options.rust else stale_reason()
        if reason:
            print(reason + "\nBuild it with:  tools/toolchain.py build", file=sys.stderr)
            return 1
        return 0

    print(bin_directory())
    return 0


if __name__ == "__main__":
    sys.exit(main())
