# Proposal: an SDK and mutable installs for third-party software

Status: proposed; nothing here is implemented. Doom is built in this tree today, as
described in [ports/doom/README.md](../ports/doom/README.md).

Software that is not part of the OS, starting with Doom, should be built outside this
repository and run without being on the sealed system volume. That takes two
boundaries the tree does not have yet:

- **An SDK**: headers, libraries and a compiler driver exported by an OS build, so
  another tree can produce DesktopOS binaries without being part of this tree's
  `meson.build`.
- **Mutable installs**: places outside `/Desktop` that the Loader runs programs from,
  with `/Apps` and `/Libraries` as writable counterparts of `/Desktop/Apps` and
  `/Desktop/Libraries`.

Third-party ports then live in a separate repository that consumes the SDK. Everything
in this repository, including `ports/`, remains part of the OS.

There is no compatibility promise in either direction. The SDK is whatever the OS build
it came from exports; a change to the OS that breaks a port is fixed in the port.

## Current behavior

**Building.** Meson never links. Every program is an archive linked by a custom target
running [link-and-split.py](../tools/link-and-split.py), because clang's bare-metal
driver on macOS delegates linking to the host's Mach-O toolchain (see
[cross/aarch64-elf.ini](../cross/aarch64-elf.ini)). The compile flags (`user_flags`,
`user_program_flags`, `user_cxx_flags`, `user_include`) and the link order (schema
archives, `libbase-dynamic`, the program's libraries, `libbase-cpp.so`, `libc++.so`,
`libbase.so`, compiler-rt) exist only as variables in the top-level
[meson.build](../meson.build). A program can only be built by being added there, as
[apps/meson.build](../apps/meson.build) adds Doom.

**Running.** [The Loader](loader.md) resolves a bare name under `/Desktop/Apps`
(`/Desktop/Services` for a service) once the system volume is active. An absolute path
also works, and its install is found lexically: `<root>/Apps/<name>` takes its
libraries from `<root>/Libraries`, and the launch fails if that directory is missing. A
program launched from outside `/Desktop/Apps` and `/Desktop/Services` gets its full path
as its application identity. Library directories are mapped once and cached for the
life of the Loader, which is safe only because `/Desktop` is sealed.

**Data volume.** The VFS links `/Home` to `/Volumes/<name>/Home` on the home volume,
creates that directory at assembly if absent, and withdraws the link when the volume
goes (see [services/storage.md](../services/storage.md#the-system-and-home-volumes)).
Settings already have a writable layer there: `/Home/Settings` overrides
`/Desktop/Settings` (see [settings.md](settings.md#domains)).

## Mutable installs

### `/Apps` and `/Libraries`

The VFS treats `Home`, `Apps` and `Libraries` as one set of mutable roots on the home
volume. Each is linked from the namespace root to the same-named directory on that
volume, created at assembly if absent, and established and withdrawn together. They are
machine-wide in the same sense `/Home` is: there is one home volume per boot.

`home=` and `homeVolume` keep their names and select the volume for all three. Whether
to rename them (for example to `data=`) is open.

The Loader's lexical install rule already gives the right answer: `/Apps/Doom` has the
install `/` and so the libraries `/Libraries`, which is the link. Programs on any other
volume follow the same rule, so a flash drive that carries `Apps/Doom` and `Libraries/`
at its root runs as `/Volumes/<stick>/Apps/Doom`. No new layout is needed for removable
media.

### Loader changes

1. **Library scope.** A program from a mutable install resolves `DT_NEEDED` against
   `/Desktop/Libraries` first, then its install's `Libraries`. A soname found in both
   binds to the system copy, and the Loader logs the shadowed file. One copy of a
   library per process is the only arrangement that works without ABI stability: a
   bundled `libskia.so` would be stale against the system `libui.so` that also needs
   it. A system program's scope is unchanged and never includes a mutable directory.
   The Loader currently hands a launch one library `Source`, so this needs a chained
   source.
2. **A missing install `Libraries` directory is an empty one**, so an install with no
   private libraries need not create it. This applies only outside `/Desktop`.
3. **No caching for mutable installs.** Only sealed library directories are cached.
   Mutable ones are walked and mapped per launch, so a library replaced between
   launches is seen. If that cost matters, a watch-invalidated cache can follow; it
   should be measured first.
4. **Bare names fall back to `/Apps`.** A bare application name not under
   `/Desktop/Apps` is looked up under `/Apps`. System names win, so a user install
   cannot replace `ls` or `Settings` by name; an absolute path still reaches it.
   Services are only ever resolved from `/Desktop/Services`.
5. **Shells.** The production `PATH` gains `/Apps` after `/Desktop/Apps`. The shell
   bar's launch field uses the Loader's bare-name lookup and needs no change of its
   own.

### Limitations to keep in mind

- **Replacing files under a running program.** Opens of an inode share one pageset,
  and removing a file releases its storage (see
  [services/files.md](../services/files.md#removal-and-limitations)). Overwriting or
  deleting an installed executable or library while a process maps it changes or
  removes that process's pages. Until desktopfs supports open-file lifetime, updating
  an install means quitting what runs from it first. This is the gap to close before
  any installer or updater exists.
- **Removing the medium.** Removal detaches pager-backed mappings, so a program run
  from a stick faults when the stick goes. The Loader should end sessions whose images
  came from a withdrawn volume, so that the failure is a clean exit rather than
  an arbitrary fault. Which component notices the withdrawal is left to the
  implementation.
- **Identity.** An application outside `/Desktop/Apps` is identified by its path.
  `/Apps/Doom` is stable, but a mount point name under `/Volumes` depends on discovery
  order, so the same program on a stick can arrive with a different identity, and
  workspace placement memory with it. Manifests, application identity and sandboxing
  are deliberately deferred; this proposal adds no manifest.

## The SDK

`ninja sdk` in a build directory writes `sdk/` beside the images. It is generated from
the same Meson variables the in-tree programs use, so the two cannot drift:

| Path | Contents |
|---|---|
| `include/` | `common-include`, `user-include`, libc++/libc++abi/libunwind and mlibc headers, the public headers of every user-space library, Skia's public headers, and the generated Cap'n Proto headers for every schema |
| `lib/` | The shared libraries installed in `/Desktop/Libraries`, as installed, `libbase-dynamic.a`, compiler-rt builtins, and the per-schema archives |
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
in-tree consumer. A small fixture, a C++ program using `libui` and Skia and a C program
using libc, is built during `ninja` by invoking the SDK's driver and cross file, not
Meson's program rules. The test build places it on the data volume under `Apps/`, and
the suite launches it by bare name from `/Apps`. That covers the driver, pkg-config
files, the `/Apps` fallback and the chained library scope in one test.

## The ports repository

A sibling repository, for example `DesktopOS-Ports`, holds third-party ports:

```
ports.py
external/<upstream>             one submodule per upstream, never modified
<port>/port.py                  how to configure, build and stage the port
<port>/patches/*.patch          changes to upstream, applied to a copy
<port>/src/                     DesktopOS-specific code, such as Doom's window and audio adapter
<port>/meson.build              only when upstream's build cannot be used
out/<arch>/Apps/, Libraries/    the staged install, laid out like a volume root
```

`ports.py build <port> --arch aarch64|x86_64|all` finds the SDK in
`../DesktopOS/build-<arch>-production/sdk` by default (`--os` and `--build test` select
another), copies the upstream source into a build directory, applies the patches,
builds, and stages into `out/<arch>`. Copying `out/<arch>` to the root of a data volume
installs everything in it. `ports.py build --all` is how an OS change that breaks ports
is found.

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

1. **Mutable installs.** The VFS's `/Apps` and `/Libraries` links, the Loader's
   chained library scope, the optional install `Libraries`, uncached mutable
   directories, the bare-name fallback and `PATH`. Tested with an in-tree program
   placed under `Apps/` on the test data volume.
2. **The SDK.** `ninja sdk`, the driver, cross files and pkg-config files. The phase 1
   fixture is rebuilt through the SDK instead of Meson's program rules.
3. **The ports repository and Doom.** Create the repository, move DoomGeneric, the
   adapter in `apps/doom` and the overlay changes as patches, and delete `apps/doom`,
   `ports/doom`, `tools/doom-port.py` and the `external/doomgeneric` submodule here.
4. **Ending sessions on media removal.** Independent of the others.

Open-file lifetime in desktopfs, application manifests and identity are outside this
proposal.
