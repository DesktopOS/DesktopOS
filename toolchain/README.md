# Toolchain

The system is compiled and linked by clang, lld and the LLVM binary tools built from
[external/llvm-project](../external/llvm-project), the same submodule the runtimes
(libc++, libc++abi, libunwind, compiler-rt and the kernel's llvm-libc) are compiled from.
[tools/toolchain.py](../tools/toolchain.py) builds them, and then [rustc and cargo](#rust)
against the same LLVM:

```bash
tools/toolchain.py build
```

It needs CMake and Ninja (`brew install cmake ninja`) and a host C++ compiler (Xcode's).
The first build compiles clang and lld for both target architectures; later builds
recompile only what changed. The result is installed in `build-toolchain/install/`, which
the [cross files](../cross) name relative to themselves.

## Why it is built here

- **One revision.** Every object the build produces is ThinLTO bitcode, so the compiler,
  archiver and linker have to be one code generator, and the runtimes compiled from the
  submodule have to agree with them. Building the tools from the submodule makes that true
  by construction, and the version moves only when the submodule does.
- **The DesktopOS target.** The patches below teach LLVM `x86_64-unknown-desktopos` and
  `aarch64-unknown-desktopos`, which no installed LLVM knows.
- **No host packages.** The tools depend on nothing a package manager installed: lld
  replaces GNU ld, and `llvm-objcopy` and `llvm-strip` replace binutils.

## Patches

[patches/llvm](patches/llvm) holds the changes to LLVM, applied in name order by
`tools/toolchain.py` to a sparse git worktree of the submodule at `build-toolchain/src`, so
the submodule itself stays the upstream revision. They are written as `git format-patch`
output, to be applied with `git apply`. To change one, edit `build-toolchain/src`, commit
there and export the commit over the patch file:

```bash
git -C build-toolchain/src format-patch -1 --stdout > toolchain/patches/llvm/0001-Add-the-DesktopOS-target.patch
```

| Patch | What it does |
|---|---|
| [0001](patches/llvm/0001-Add-the-DesktopOS-target.patch) | Adds the `desktopos` OS to LLVM's triples, the predefined macros `__desktopos__`, `__unix__`, `__unix` and (in GNU modes) `unix`, and a clang driver for it. See [The target](#the-target). |

## Keeping it current

`tools/toolchain.py build` records what it built from in
`build-toolchain/install/toolchain.json`: the submodule revision, a hash of the patches and
one of its own configuration. Configuring a build directory runs
[check-toolchain.py](../tools/check-toolchain.py), which refuses a toolchain that is
missing or no longer matches, and any tool the cross file names from somewhere else. After
moving the submodule or editing a patch, build the toolchain again and reconfigure.

Changing the compiler does not rebuild a configured directory by itself, since Meson
records the compiler when it configures: `meson setup --wipe build-<arch>` does.

## The target

`desktopos` is an operating system in LLVM's triples. For it, clang:

- predefines `__desktopos__`, `__ELF__`, the `unix` family (`__unix__`, `__unix` and, in GNU
  language modes, `unix`) and, with `-pthread`, `_REENTRANT`;
- searches a sysroot's `include/c++/v1` (libc++), then its own headers, then the sysroot's
  `include/`, and links against the sysroot's `lib/`;
- links with ld.lld, 4 KiB pages, an `.eh_frame_hdr`, and no program interpreter: a program
  is placed at `0x400000` unless it asks for `-pie`, and gets the startup archive
  `libbase-dynamic.a`, then `libbase-cpp`, `libc++`, `libbase` and compiler-rt's builtins,
  the libraries a shared library records only if it uses them;
- refuses `-static` and `-stdlib=libstdc++`, and defaults to asynchronous unwind tables and
  no position-independent code, as the system's own programs are built.

The ABI is the bare-metal target's: the two predefine the same types, sizes and alignments,
differing only in the macros above. User space is compiled for it; the tree still names its
include roots and links each image with ld.lld itself, so the driver's defaults matter to
[the SDK](../library/sdk.md), which is laid out as such a sysroot. The kernel and the EFI
loader stay on the bare-metal triples (`x86_64-pc-elf`, `aarch64-unknown-elf`), since
nothing about a user-space environment applies to them.

## Rust

After LLVM, `tools/toolchain.py build` builds rustc and cargo and installs them in the
same `build-toolchain/install/`, with the libraries for the build machine and for both
DesktopOS targets under `lib/rustlib/`.

- **Source.** The release's source archive, `rustc-<version>-src.tar.xz` from
  static.rust-lang.org, pinned by version and SHA-256 in `tools/toolchain.py`. It is not a
  submodule: Rust's repository has submodules of its own, its copies of LLVM and GCC among
  them, which this repository's `git submodule update --init --recursive` would fetch. The
  archive carries what the build uses and the crates it depends on (`vendor/`), so the build
  fetches nothing else but the previous release's compiler, which Rust's bootstrap builds
  with.
- **Patches.** The archive is extracted to `build-toolchain/rust-src`, without Rust's copy of
  LLVM and its test suite, as a git repository whose first commit, tagged `upstream`, is the
  release, and whose later commits are [patches/rust](patches/rust), applied with `git am`.
  `vendor/` is not tracked. It is extracted again whenever the release or a patch changes.
- **LLVM.** rustc links the LLVM libraries of `build-toolchain/llvm` through that build's
  `llvm-config`, which `tools/toolchain.py` builds but does not install. So rustc's code
  generator is the same revision as clang's, and it knows the DesktopOS triples.
- **Build.** One stage, from `build-toolchain/rust/bootstrap.toml`, which `tools/toolchain.py`
  writes: the previous release compiles the compiler that is installed, and that compiler
  builds the libraries. Cargo is the one tool.

What it built from is recorded in `build-toolchain/install/rust.json`, apart from
`toolchain.json`, so building Rust or changing its patches leaves build directories
configured against the C toolchain current. It is built again when LLVM is.
`tools/toolchain.py check --rust` says whether it is current, and a test build's configure
requires it, since a test build builds the [SDK's Rust fixture](../library/sdk.md#keeping-it-honest).

On 2026-10-17, on a 10-core Mac with 16 GB, with LLVM already built, `tools/toolchain.py build
--jobs 8` built Rust in 6 minutes. It downloads 253 MB, extracts 2.8 GB and builds 4.3 GB in
`build-toolchain/rust`.

To change a patch, commit in `build-toolchain/rust-src` and export every commit after the
release over the patch files:

```bash
git -C build-toolchain/rust-src format-patch --output-directory "$PWD/toolchain/patches/rust" upstream
```

| Patch | What it does |
|---|---|
| [0001](patches/rust/0001-Add-the-DesktopOS-targets.patch) | Adds `x86_64-unknown-desktopos` and `aarch64-unknown-desktopos`. See below. |

### The Rust targets

The Rust targets have the same names as clang's, and the same `target_os`, `desktopos`.
They are in the `unix` family, with no `target_env`. For them, rustc:

- links with `desktop-cc`, the [SDK's driver](../library/sdk.md#the-compiler-driver), by
  default, so a build names the SDK's copy as the linker, and does not pass
  `-nodefaultlibs`, so the driver adds the startup archive and the base libraries every
  program links;
- compiles position-independent objects, so they can go into shared libraries, and links
  programs at a fixed address rather than as position-independent executables, as the
  system's own are; with full RELRO and no run path;
- compiles for the system's baselines: `x86-64-v3`, and `armv8-a` without outline atomics,
  which would need a run-time check nothing here supplies.

The targets have `core`, `alloc` and `compiler_builtins`, but no standard library yet. A
`no_std` program supplies a `#[panic_handler]`, and `rust_eh_personality`, since `core` is
built to unwind and its unwind tables name one.
