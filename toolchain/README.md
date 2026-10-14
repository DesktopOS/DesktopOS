# Toolchain

The system is compiled and linked by clang, lld and the LLVM binary tools built from
[external/llvm-project](../external/llvm-project), the same submodule the runtimes
(libc++, libc++abi, libunwind, compiler-rt and the kernel's llvm-libc) are compiled from.
[tools/toolchain.py](../tools/toolchain.py) builds them:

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

[patches/](patches) holds the changes to LLVM, applied in name order by
`tools/toolchain.py` to a sparse git worktree of the submodule at `build-toolchain/src`, so
the submodule itself stays the upstream revision. They are written as `git format-patch`
output, to be applied with `git apply`. To change one, edit `build-toolchain/src`, commit
there and export the commit over the patch file:

```bash
git -C build-toolchain/src format-patch -1 --stdout > toolchain/patches/0001-Add-the-DesktopOS-target.patch
```

| Patch | What it does |
|---|---|
| [0001](patches/0001-Add-the-DesktopOS-target.patch) | Adds the `desktopos` OS to LLVM's triples, the predefined macros `__desktopos__`, `__unix__`, `__unix` and (in GNU modes) `unix`, and a clang driver for it. See [The target](#the-target). |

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
