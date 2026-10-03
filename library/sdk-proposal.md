# Proposal: an SDK for third-party software

Status: proposed; the SDK and the ports repository are not implemented. Application
bundles, which this proposal's ports are installed as, are implemented and described
in [loader.md](loader.md#application-bundles). Doom is built in this tree today, as
described in [ports/doom/README.md](../ports/doom/README.md).

Software that is not part of the OS, starting with Doom, should be built outside this
repository and installed as a bundle on the user volume. That needs an **SDK**:
headers, libraries and a compiler driver exported by an OS build, so another tree can
produce DesktopOS binaries without being part of this tree's `meson.build`.

Third-party ports then live in a separate repository that consumes the SDK. Everything
in this repository, including `ports/`, remains part of the OS.

There is no compatibility promise in either direction. The SDK is whatever the OS build
it came from exports; a change to the OS that breaks a port is fixed in the port.

## Current behavior

Meson never links. Every program is an archive linked by a custom target running
[link-and-split.py](../tools/link-and-split.py), because clang's bare-metal driver on
macOS delegates linking to the host's Mach-O toolchain (see
[cross/aarch64-elf.ini](../cross/aarch64-elf.ini)). The compile flags (`user_flags`,
`user_program_flags`, `user_cxx_flags`, `user_include`) and the link order (schema
archives, `libbase-dynamic`, the program's libraries, `libbase-cpp.so`, `libc++.so`,
`libbase.so`, compiler-rt) exist only as variables in the top-level
[meson.build](../meson.build). A program can only be built by being added there, as
[apps/meson.build](../apps/meson.build) adds Doom.

## Bundles

A bundle is the unit that is installed, moved and deleted, and the natural home for a
manifest once application identity and sandboxing are designed. Until then, naming the
program after its directory stands in for one. Bundles are relocatable, so the same
directory runs as `/User/Apps/Doom/Doom` or `/Volumes/<stick>/Doom/Doom`.

zsh searches `PATH` itself and skips directories, so bundles are launched from zsh by
absolute path. A per-bundle `PATH` entry or a generated view of main executables can
follow if that proves inconvenient.

### Limitations to keep in mind

- **Replacing files under a running program.** Overwriting or deleting a bundle's
  program or library while a process maps it changes or removes that process's pages
  (see [loader.md](loader.md#application-bundles)). Until desktopfs supports open-file
  lifetime, updating a bundle means quitting what runs from it first. This is the gap
  to close before any installer or updater exists.
- **Removing the medium.** Removal detaches pager-backed mappings, so a program run
  from a stick faults when the stick goes. The Loader should end sessions whose images
  came from a withdrawn volume, so that the failure is a clean exit rather than an
  arbitrary fault. Which component notices the withdrawal is left to the
  implementation.
- **Identity.** An application outside `/Desktop/Apps` is identified by its path.
  `/User/Apps/Doom/Doom` is stable, but a mount point name under `/Volumes` depends on
  discovery order, so the same bundle on a stick can arrive with a different identity,
  and workspace placement memory with it. Manifests, application identity and
  sandboxing are deliberately deferred.

### Duplicate libraries

Bundling trades sharing for isolation. Two later optimizations could recover some of it,
and neither is needed yet:

- **On disk**, desktopfs could share identical blocks between files. That saves space
  only: the page cache belongs to an inode, so two identical files still occupy memory
  twice.
- **In memory**, the Loader could map one copy for every bundle carrying an identical
  library. That needs a trusted content identity. The ELF build ID is cheap but
  unauthenticated: one bundle could ship a library carrying another's build ID, load
  first, and have the other run its code, which matters once bundles are sandboxed. A
  per-file digest computed by the filesystem when the file is written would be safe;
  desktopfs computes SHA-256 only for whole-volume seals today.

What is duplicated is little: read-only pages of position-independent libraries are the
shareable part, and relocated data is private to each process either way. Measure
before building either.

## The SDK

`ninja sdk` in a build directory writes `sdk/` beside the images. It is generated from
the same Meson variables the in-tree programs use, so the two cannot drift:

| Path | Contents |
|---|---|
| `include/` | `common-include`, `user-include`, libc++/libc++abi/libunwind and mlibc headers, the public headers of every user-space library, Skia's public headers, and the generated Cap'n Proto headers for every schema |
| `lib/` | The shared libraries installed in `/Desktop/Libraries`, `libbase-dynamic.a`, compiler-rt builtins, and the per-schema archives |
| `bin/` | `desktop-cc`, `desktop-c++`, plus `ar`, `objcopy` and `strip` pointing at the build's LLVM |
| `share/desktop-sdk.json` | Architecture, LLVM directory, OS commit and build type, compile flags per language, and the program and shared-library link arguments |
| `share/meson-cross.ini`, `share/toolchain.cmake` | Cross files naming the wrappers |
| `lib/pkgconfig/` | One `.pc` per library: `skia` carries Skia's public defines, `ui`, `window`, `drawing`, `settings`, `font`, `base-cpp`, and `capnp-<schema>` for a schema archive and its headers |

Every library is exported, including Skia and libui. A port written against the native
APIs, like Doom's adapter, uses the same headers and pkg-config names as one written
against libc alone.

### The compiler driver

`desktop-cc` and `desktop-c++` read `desktop-sdk.json` and present an ordinary cross
compiler to a build system:

- **Compiling** (`-c`, `-E`, `-S`, `-M*`) runs the recorded clang with the target,
  freestanding, include and language flags prepended.
- **Linking** runs ld.lld through `link-and-split.py`'s logic, with `-shared` choosing
  the shared style and anything else the program style: fixed image base, `_start`,
  `--gc-sections`, `--eh-frame-hdr`, the base libraries in the in-tree order and
  compiler-rt last. `-L`, `-l`, `-Wl,` and object inputs are passed through, and source
  inputs are compiled to temporary objects first. Each image gets a `.dbg` companion.

Programs are linked at a fixed address and compiled `-fno-pic`, as in-tree programs
are; a port's own shared libraries are PIC. The driver keeps
`-ftype-visibility=default` so exception types and RTTI keep one identity across
objects, and leaves symbol visibility at upstream's default.

The tree's objects are ThinLTO bitcode, and compiler, linker and `llvm-project` must
be one LLVM. The driver refuses to run when the clang it finds is not the one recorded
in `desktop-sdk.json`, reusing [check-toolchain.py](../tools/check-toolchain.py).

### Keeping it honest in this tree

The ports repository is not part of this tree's test suite, so the SDK needs an
in-tree consumer. The suite's bundle fixture (`BundleFixture` and
`libbundlefixture.so`, in [apps/testsuite/bundle.cpp](../apps/testsuite/bundle.cpp))
would be built by invoking the SDK's driver and cross file rather than Meson's program
rules, with a C++ program using `libui` and Skia added beside it.

## The ports repository

A sibling repository, for example `DesktopOS-Ports`, holds third-party ports:

```
ports.py
external/<upstream>             one submodule per upstream, never modified
<port>/port.py                  how to configure, build and stage the port
<port>/patches/*.patch          changes to upstream, applied to a copy
<port>/src/                     DesktopOS-specific code, such as Doom's window and audio adapter
<port>/meson.build              only when upstream's build cannot be used
out/<arch>/<Bundle>/            the staged bundles
```

`ports.py build <port> --arch aarch64|x86_64|all` finds the SDK in
`../DesktopOS/build-<arch>-production/sdk` by default (`--os` and `--build test` select
another), copies the upstream source into a build directory, applies the patches,
builds, and stages a bundle into `out/<arch>`. Copying a bundle into `Apps/` on a user
volume installs it, and one anywhere else on a volume runs by path. Staging refuses a
bundled library whose soname the SDK exports unless the recipe says it means to shadow
it, so an accidental shadow is found on the build machine rather than at launch. `ports.py build --all` is how an OS change that
breaks ports is found.

**Upstream's build system first.** With the driver and cross files, a Meson or CMake
project should configure without changes, and autotools or a plain Makefile takes
`CC=desktop-cc`. Recipes write their own `meson.build` only for upstreams whose build
cannot be driven that way, such as DoomGeneric's.

**Patches rather than generators.** Third-party changes are `git format-patch` files
applied with `git apply`, which fails on drift as loudly as an anchored replacement does
and can be sent upstream unchanged. `ports.py edit <port>` checks the upstream out with
the patches as commits, and `ports.py save <port>` writes them back. In-tree system
ports keep their Python generators, which mostly synthesize configuration rather than
edit code.

Each port's README records the OS commit it last built and ran against.

## Order of work

Each phase is tested and committed separately.

1. **The SDK.** `ninja sdk`, the driver, cross files and pkg-config files. The bundle
   fixture is rebuilt through the SDK instead of Meson's program rules.
2. **The ports repository and Doom.** Create the repository, move DoomGeneric, the
   adapter in `apps/doom` and the overlay changes as patches, and delete `apps/doom`,
   `ports/doom`, `tools/doom-port.py` and the `external/doomgeneric` submodule here.
3. **Ending sessions on media removal.** Independent of the others.

Open-file lifetime in desktopfs, deduplication, application manifests and identity are
outside this proposal.
