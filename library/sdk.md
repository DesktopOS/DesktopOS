# The SDK

The build of each architecture writes `out/<arch>/sdk/`: headers, libraries, a compiler driver,
cross files and pkg-config files, so a tree outside this repository can build DesktopOS
programs and shared libraries without being part of this tree's `meson.build`. Such
programs are installed as application bundles (see
[loader.md](loader.md#application-bundles)). Its main consumer is the
[ports repository](#ports).

The SDK is whatever the OS build it came from exports. There is no compatibility promise
in either direction: a program built against one SDK is rebuilt against the next.

[tools/mksdk.py](../tools/mksdk.py) writes it, from arguments the top-level
[meson.build](../meson.build) assembles out of the same variables in-tree programs are
compiled and linked with (`user_flags`, `user_cxx_flags`, `user_include`, the link order
of the program loop), so the two describe one build. It is the same for both modes. A plain
`ninja` builds it for its consumers in the tree, lldb-server and the test media's fixtures
(below); `ninja sdk` builds it alone.

## Layout

| Path | Contents |
|---|---|
| `include/` | The C library's and the system's headers, merged from the user-space include path's roots in search order, so a header an earlier root has hides a later root's, as it does in the tree (library/base/mlibc's hide mlibc's own). Also the generated headers outside those roots: every interface's `<schema>.capnp.h` and `<schema>.rpc.h`, and the icon names as `icons/<set>.h`; and third-party public headers, among them Khronos's `vulkan/vulkan_core.h` and `vk_video/`, which [`<vulkan/vulkan_desktop.h>`](../user-include/vulkan/vulkan_desktop.h) includes |
| `include/c++/v1/` | libc++'s and libc++abi's headers, merged the same way, with user space's `__config_site` and the override of libc++'s locale backend. Kept apart from `include/` because libc++ reaches the C library's headers with `#include_next` |
| `include/skia/include/` | Skia's public headers, found as `"include/core/..."` through the `skia` package |
| `lib/` | The shared libraries a program can link (`libbase.so`, `libc++.so`, `libbase-cpp.so`, `libvulkan.so` and every library in `user_libraries`), `libbase-dynamic.a`, `libclang_rt.builtins.a`, `libcapnp-<schema>.a` for each interface no shared library carries, and empty `libm.a`, `libpthread.a`, `libdl.a` and `librt.a`, since `libbase.so` is all of the C library, for builds that link those unconditionally |
| `lib/pkgconfig/` | A package per library and per interface; see below |
| `bin/` | `desktop-cc`, `desktop-c++`, [`desktop-cargo`](#rust), [`desktop-go`](#go), [`desktop-pkg-config`](#pkg-config), and `ar`, `ranlib`, `nm`, `objcopy` and `strip` wrappers naming the build's tools |
| `share/desktop-sdk.json` | Architecture, target triple, the OS's [version](../building.md#releases) and commit, the build's tools and the toolchain's stamp, compile flags per language, what each link style adds to clang's, Rust's cargo, rustc and stamp, and Go's root and stamp |
| `share/rust/libc/` | The libc crate with DesktopOS's module, the one the toolchain's standard library was built with |
| `share/meson-cross.ini`, `share/toolchain.cmake`, `share/cmake/` | Cross files naming the wrappers. CMake's platform file, `share/cmake/Platform/DesktopOS.cmake`, also makes the SDK the place `find_library`, `find_path` and CMake's Find modules look: `lib/`, and `include/` for headers |
| `share/link-and-split.py` | The link step, shared with the tree |
| `share/mkicons.py` | The icon compiler, for a bundle's own icon set; see [Bundle icons](#bundle-icons) |
| `share/license_notices.py` | What collects the license notices of sources that carry theirs in each file, for a bundle's `Licenses`; see [licenses.md](../licenses.md) |
| `share/mesa/xe_virtio_desktop.c` | Mesa's side of the [xe native context](../drivers/gpu.md#the-intel-native-context), for the Mesa that [Linux's programs](../services/vms.md#the-gpu) load, which includes it with the SDK's `<gpu/xe_native.h>` |
| `share/skia/fonts.cpp`, `share/skia/include/skia/fonts.h` | The system's font manager, for a program that builds its own Skia, as Chromium does, to compile against that Skia with `share/skia/include` ahead of the SDK's headers; see [the Skia port](../ports/skia/README.md#text) |

The SDK is a sysroot for clang's DesktopOS target ([toolchain](../toolchain/README.md#the-target)):
`clang --target=x86_64-unknown-desktopos --sysroot=<sdk>`, or `aarch64-unknown-desktopos`,
finds its headers and links against its libraries with no further flags, which is how a
build system that drives clang itself would use it. The driver below adds the tree's
compile flags and debug files on top.

Everything inside is found relative to the SDK directory, so it can be moved. The tools
it names are not copied: `bin/` and the driver run the toolchain the OS was built with.

The export copies only files that changed, keeping their modification times, so a
project built against the SDK recompiles only what an OS change reached, and removes
files it no longer produces. Archives are rewritten as ordinary archives, since Meson's
are thin archives naming members in the build tree. Headers are filtered by name, and an
extensionless file is taken only if it reads like a header, which keeps libc++'s
`<vector>` and leaves out `OWNERS` files and capnp's test data. Include roots that are
build directories are copied whole, so a few unrelated generated headers come along,
among them the kernel's own libc++ configuration, which `include/c++/v1`'s hides.

## The compiler driver

[tools/desktop-cc.py](../tools/desktop-cc.py), installed as `bin/desktop-cc` and, by
link, `bin/desktop-c++`, presents an ordinary cross compiler to a build system.

- **Compiling** (`-c`, `-E`, `-S`, `-M`, `-MM`, `-fsyntax-only`) and queries
  (`--version`, `-dumpmachine`, `-print-*`) run the recorded clang, or clang++ for
  `desktop-c++`, with the target, the SDK as sysroot, the SDK's flags and the
  [file name maps](#file-names) before the caller's arguments, so the caller's own `-O`,
  `-std` or `-fPIC` wins.
- **Linking** is anything else. Sources among the inputs are compiled to temporary
  objects first. clang then links them as its DesktopOS driver links any program or,
  with `-shared`, shared library: a position-independent executable, the startup archive
  `libbase-dynamic.a`, then `libbase-cpp.so`, `libc++.so`, `libbase.so` and compiler-rt,
  the shared ones under `--as-needed` for a shared library. `desktop-cc` adds
  `--gc-sections` to a program, as the tree's links have. The caller's objects,
  archives, `-L`, `-l` and `-Wl,` arguments keep their order, linker options reaching
  the linker through `-Xlinker`. `-nostdlib`, `-nodefaultlibs` and `-nostartfiles`
  leave out what they name. `-pie` and `-no-pie` are ignored, so every program is a
  position-independent executable, as the system's own are. Objects are `-fPIE` by
  clang's default; a build system asks for `-fPIC` for a shared library's objects, and
  `desktop-cc` adds it when it compiles a shared library's sources itself. Each image is
  linked with `-z now` and `-z pack-relative-relocs`, as the tree's are
  ([image placement](loader.md#image-placement-and-relocation)), gets a `.dbg` companion and
  a build ID, and is stripped, as in-tree images are, except that it
  keeps only its exported names rather than every function's
  ([naming frames](../services/crashreporter.md#naming-frames)).
- `-Wl,--version` prints ld.lld's version, which is how Meson identifies the linker.
- **A launcher.** Where the environment has `DESKTOP_COMPILER_LAUNCHER`, a command such as `ccache`
  with any arguments of its own, what only compiles (`-c`) runs through it: the launcher is
  given clang's whole command, so a cache sees every flag and header the object depends on.

Differences from the tree, each deliberate:

- **Include roots.** The tree names its include roots with `-nostdlibinc`; the SDK is the
  driver's sysroot instead. Both are hosted, so `main` is the C library's entry point whatever
  its signature, and the compiler may treat C library functions as builtins.
- **Visibility.** Symbols keep upstream's default visibility.
  `-ftype-visibility=default` is kept, so exception types and RTTI have one identity
  across objects.
- **No `-Wall`.** The tree's warning policy is the tree's.
- **A shared library without `-soname`** is given its output's file name, since the
  Loader resolves `DT_NEEDED` by soname and ld.lld would otherwise record the path it
  was linked from.
- **Run paths are dropped.** The Loader finds libraries in the program's bundle and
  `/Desktop/Libraries` and reads no run path, so the build directory paths Meson adds
  would only carry a build machine's path into the image.
- **No static programs.** `-static` is refused: every program links the base libraries.

The tree's objects, and so `libbase-dynamic.a`, compiler-rt and the interface archives,
are ThinLTO bitcode, and compiler, linker and those archives must be one LLVM. Configuring
the tree checks that ([check-toolchain.py](../tools/check-toolchain.py)); the driver
records the compiler's resolved path and the toolchain's stamp at export, and refuses to
run when either has changed, as rebuilding the toolchain after a submodule bump does,
asking for the OS to be rebuilt and the SDK exported again.

## Rust

[tools/desktop-cargo.py](../tools/desktop-cargo.py), installed as `bin/desktop-cargo`, is the
toolchain's cargo set up for the SDK's target: `desktop-cargo build` builds a package for
DesktopOS. It names the target (the SDK's triple, which is Rust's name too), the toolchain's
rustc, `desktop-cc` as the linker, and `desktop-cc`, `desktop-c++` and `ar` as the C compiler, C++
compiler and archiver of crates that build C, through the cc crate's `CC_<target>` and the rest.
These are environment variables, so the caller's own configuration and `--target` still apply. A
program links the standard library statically and the base libraries as any program does; a
`cdylib` is the one kind of shared library. See
[the Rust targets](../toolchain/README.md#the-rust-targets) and
[the standard library](../toolchain/README.md#the-standard-library).

Crates reach the C library through crates.io's libc crate, which has no DesktopOS module, so the
SDK carries one that does, `share/rust/libc`, and `desktop-cargo` patches crates.io's libc to it
with a `[patch]`. Cargo keeps a lock file's existing libc over a patch, so a package whose
`Cargo.lock` already names one moves to the SDK's with `desktop-cargo update -p libc`.

Cargo applies no `[patch]` to vendored crates, which is how the tree's own packages and the
[ports](#ports) build, offline. There each vendored release of libc is replaced with the SDK's
copy, keeping the release's version and package checksum so the lock file holds, and
`DESKTOP_CARGO_VENDORED_LIBC` tells `desktop-cargo` to leave the patch out.

Crates.io crates other than libc that need a change for DesktopOS, such as those with a list of
operating systems to choose an implementation from, are patched in the ports repository.

`desktop-cargo` refuses to run when Rust has been rebuilt since the SDK was exported, since the
SDK's libc and the toolchain's standard library go together.

The toolchain also has rustc's own libraries and the standard library's source, for builds that
compile the standard library themselves or drive the compiler, such as Chromium's; see
[For Chromium](../toolchain/README.md#for-chromium).

## Go

[tools/desktop-go.py](../tools/desktop-go.py), installed as `bin/desktop-go`, is the toolchain's
`go` command set up for the SDK: `desktop-go build` builds a Go package for DesktopOS. It sets
`GOOS=desktopos`, `GOARCH` for the SDK's architecture (with `GOAMD64=v3`, the system's baseline,
unless the caller chose a level), the SDK's `desktop-cc` and `desktop-c++` as `CC` and `CXX`, since
`desktop-cc` links every Go program, `desktop-pkg-config` as `PKG_CONFIG`, `GOTOOLCHAIN=local`, so
a `go.mod` naming a newer Go fails rather than downloading a toolchain without DesktopOS, and
`CGO_ENABLED=1` unless the caller set it, as `go` sets it where it finds a C compiler but not when it
builds for another system. These are environment variables, so the caller's other Go settings still
apply. See [Go](../toolchain/README.md#go) for
the port and what it does not do.

A Go package reaches the system's C++ interfaces through cgo, with C++ files of its own behind a C
header, `#cgo CXXFLAGS: -std=c++23` and `#cgo pkg-config:` with the [packages](#pkg-config) they use.
The Tailscale port's `net/desktopnet` does so for [tunnels](../services/network.md#tunnels).

`desktop-go` refuses to run when Go has been rebuilt since the SDK was exported. `DESKTOP_GO_ROOT`
names another Go tree to run instead, for work on the port itself.

`share/go/x-sys` is [`golang.org/x/sys`](../toolchain/README.md#golangorgxsys) with DesktopOS's files,
the release `desktop-sdk.json`'s `go.x-sys` names. Crates.io's libc has no DesktopOS module and
`desktop-cargo` patches in the SDK's; Go has no such patching of a vendored module, so a Go
[port](#ports) puts this copy in place of the release it vendors. Other modules that need a change
for DesktopOS, such as `golang.org/x/term` with its list of operating systems, are patched in the
ports repository.

## File names

A port's image names no directory of the machine that built it, provided its build names its
source root. `__FILE__`, which assertions print, Rust's `file!()` and panic locations, and debug
data name:

- the SDK's files `/sdk/...`, such as `/sdk/include/c++/v1/vector`, and the toolchain's, such
  as clang's own headers, `/toolchain/...` (`desktop-cc`); `desktop-cargo` names the SDK's
  `/sdk/...` and cargo's home `/cargo/...`;
- the Rust standard library's `/rustc/<commit>/library/...`, as the toolchain built it. The
  toolchain's sysroot holds the library's source as well, in `lib/rustlib/src/rust`, and rustc
  names its files by their path there in what a crate compiles from the library's generic and
  inline functions, such as their panic locations, unless a `--remap-path-prefix` maps that
  directory. `desktop-cargo` maps it to `/rustc/<commit>`, which the SDK's description records
  as `rust.source`;
- with `DESKTOP_SOURCE_ROOT` set to a directory, that directory's files relative to it, for
  `desktop-cc` and `desktop-cargo` alike. Debug data records the directory each compile ran in
  relative to the root, and the root relative to that directory, so a debugger or
  `llvm-symbolizer` run from the root finds the sources. A compile run outside the root records
  its directory as `.`, and the root's files relative to that directory when the root is below
  it, or else relative to the root.

Without `DESKTOP_SOURCE_ROOT`, a port's own files keep the names its build system gives them,
often absolute. The ports repository's `ports.py` sets it to its checkout, and the tree's own
builds against the SDK to the repository ([building.md](../building.md#file-names)). A Go build
names its own files by module path with `-trimpath`, which the ports and the tree's Go fixture
pass; the C that cgo compiles goes through `desktop-cc`.

A debugger finds files under `/sdk` with a source map to the SDK's directory, such as lldb's
`settings set target.source-map /sdk out/x86_64/sdk`.

## pkg-config

Each `.pc` file locates the SDK through `${pcfiledir}`. The Meson cross file and the CMake
toolchain file point the build machine's `pkg-config` at them; `bin/desktop-pkg-config` runs it
over this SDK's packages, for builds that take a pkg-config program instead, as Chromium's GN
build does. It ignores the machine's own packages, and searches the directories in
`DESKTOP_PKG_CONFIG_PATH` first, where a port puts the packages of libraries it builds itself.

- **A library's package** has the name declared in `user_libraries` and requires the libraries
  its public headers use, which each library declares beside its link in
  `user_library_requires`. [libpng](../ports/libpng/README.md),
  [zlib](../ports/zlib/README.md), [libjpeg-turbo](../ports/libjpeg-turbo/README.md)'s
  `libjpeg` and `libturbojpeg`, [zstd](../ports/zstd/README.md)'s `libzstd`,
  [brotli](../ports/brotli/README.md)'s `libbrotlicommon`, `libbrotlidec` and `libbrotlienc`,
  [libwebp](../ports/libwebp/README.md)'s `libwebp`, `libsharpyuv`, `libwebpdemux` and
  `libwebpmux`, [dav1d](../ports/dav1d/README.md)'s `dav1d`,
  [libavif](../ports/libavif/README.md)'s `libavif`, [opus](../ports/opus/README.md)'s `opus`,
  [libva](../ports/libva/README.md)'s `libva` and `libva-desktop`,
  [curl](../ports/curl/README.md)'s `libcurl`,
  [SQLite](../ports/sqlite/README.md)'s `sqlite3` and
  [OpenSSL](../ports/openssl/README.md)'s `libcrypto` and `libssl` carry their upstream
  versions (libva's the VA-API version, as upstream's do), and an `openssl` package requires
  both, as upstream installs it. `libva-desktop` requires `libva`. `skia` carries Skia's public defines and include
  directories, `libavif` upstream's `AVIF_DLL`, and `libsharpyuv` and `opus` the directories of
  their headers, as their upstream packages do.
- **`mediaextension`** is what a [media extension](media/extensions.md) links: `serve` and the
  `Provider` it serves, in `<media/extension.h>`, over the types of `<media/streams.h>`.
- **`base-cpp`** names nothing to link, since every program links `libbase-cpp.so`.
- **`capnp-<schema>`** is each interface's package. Its headers are on the global path
  already. An interface a shared library includes is used from there, as in the tree,
  so its package requires that library (`base-cpp` for the registry, logger, file system
  and the other interfaces of [base_cpp_schemas](../meson.build)); any other links its
  archive.

## Keeping it honest

[apps/testsuite/sdk](../apps/testsuite/sdk/meson.build) is a Meson project built the
way one outside the tree is, with nothing from the tree but the SDK's cross file. The
build builds it for the test media through [build-with-sdk.py](../tools/build-with-sdk.py), which
configures it once and cleans it whenever the SDK was exported again, since nothing in
the project's own build tracks the base libraries the driver adds. Its products are the
test bundles the suite's `useBundles` runs:

- `BundleFixture` and `libbundlefixture.so`, built twice with one soname: the system's
  copy answers 1 and the bundle's 42, so the exit code says which copy the Loader bound.
- `PngFixture`, which finds libpng and zlib through pkg-config and checks PNG and
  gzip round trips, malformed input, interlaced palette expansion and metadata.
- `JpegFixture`, which finds libjpeg and TurboJPEG through pkg-config and checks
  JPEG coding, higher precisions, transforms, image helpers and error recovery
  ([port contract](../ports/libjpeg-turbo/README.md)).
- `UiFixture`, which finds `ui` and `skia` through pkg-config, lays out and paints a
  button into a raster surface, and exits 0 only if something was drawn.
- `SettingsFixture`, a bundle with a [settings domain](#bundle-settings) of its own.
- `MediaFixture`, a [media extension](media/extensions.md#writing-one) linking `mediaextension`,
  which the suite's `usePreviews` plays films through.
- `RustFixture`, a cargo package, [apps/testsuite/sdk/rust](../apps/testsuite/sdk/rust),
  built by [build-with-cargo.py](../tools/build-with-cargo.py) with `desktop-cargo`, offline,
  and depending on crates.io's libc, which reaches the SDK's. It checks the
  [standard library](../toolchain/README.md#the-standard-library)'s fundamentals: arguments,
  the environment, files and links, threads with their locals and names, locks, channels,
  unwinding, clocks, and starting itself again as a child.
- `LibcTest`, the [libc crate's check](../toolchain/README.md#the-libc-crate), built the same
  way from `toolchain/libc-test`.
- `GoFixture`, a Go module, [apps/testsuite/sdk/go](../apps/testsuite/sdk/go), built by
  [build-with-go.py](../tools/build-with-go.py) with `desktop-go`, offline. It checks the
  [runtime and standard library](../toolchain/README.md#go)'s fundamentals: arguments, the
  environment, goroutines on several threads, timers, the collector, a nil dereference recovered as
  a panic, a loop without calls preempted, threads ending with goroutines locked to them, files and
  directories, starting itself as a child with pipes, an interrupt it asked for and one ending a busy
  child that did not, TCP over loopback, a time zone and the system's certificates. It also calls C,
  is called from C on its own threads and on threads the C library started, and blocks in C while
  another goroutine runs ([cgo](../toolchain/README.md#cgo)). `GoFixtureNoCgo` is the same module
  built with `CGO_ENABLED=0`, whose runtime starts its threads itself.
- `XSysTest`, the [golang.org/x/sys check](../toolchain/README.md#golangorgxsys), built the same
  way from `toolchain/x-sys-test` with the SDK's copy of the module.

`tools/sdk_test.py` checks the driver's reading of command lines and the export's
rewriting of include flags without a toolchain.

The CMake toolchain file is not exercised by the suite. On 2026-10-03, with CMake 4 and
`build-aarch64/sdk`, a project with a shared library and a program using `ui` through
`pkg_check_modules` configured and linked, with the expected sonames and `DT_NEEDED`
entries. On 2026-10-09, with CMake 4.4.3 and both production SDKs, the ports
repository's LibVNCServer build found the SDK's zlib, libjpeg-turbo and OpenSSL through
`FindZLIB`, `FindJPEG` and `FindOpenSSL`.

## Bundle icons

A bundle's launcher entries name their icons in the bundle's own set, `Icons.icons` beside its
program ([launcher.md](../apps/shell/launcher.md#icons)). It is compiled from SVG with the same
compiler as the system's sets, which reads a manifest of the icon names and their sources in the
format [icons/README.md](../icons/README.md#manifest) describes:

```
python3 <sdk>/share/mkicons.py --manifest icons.json --output Icons.icons
```

Its colors are drawn as authored unless the manifest's `colors` maps them to roles. The launcher
draws an entry's icon 16 units square, so a 16-unit `viewBox` draws one unit to a unit; a set that
does not open, or an icon it does not hold, draws the generic application picture instead.

## Bundle settings

A bundle with settings of its own carries their schema beside its program as
`Settings.schema.json`, at most 64 KB, and links the `settings` package. The schema declares the
domain `apps.<program>`, and the program opens it with `domain::openApplication`, which finds the
schema from where the Loader says the program is, so the bundle reads its own wherever it is
installed. What a person changes goes to `/User/State/<Program>/Settings.json`, in the program's
data directory.
[settings.md](settings.md#application-domains) describes the domain, and
[`apps/testsuite/sdk/settings.cpp`](../apps/testsuite/sdk/settings.cpp) is a bundle that uses one.

The system's Settings window does not show an application's settings; a bundle presents its own.
What it remembers rather than what a person chooses belongs in `/User/State/<Program>` instead (see
[settings.md](settings.md#program-state)).

## What a bundle sees

A bundle [installed](loader.md#installed-bundles) in `/User/Apps` that the desktop opens sees only
what an [opened program](loader.md#opened-programs) does: the system volume, the settings and fonts to read, `/dev`, a `/tmp` of its own, its own directory to
read, and its data directory, `/User/State/<Program>`, to write. Anything else it needs, such as a
folder of documents or a game's files, its `Manifest.json` declares in `files`:

```json
{"program": "Doom", "uses": ["windows", "audio"], "files": {"/Home/Doom": "write"}}
```

The first time it is opened, its [review sheet](../services/policy.md#the-review-sheet) asks the
person about those folders and about what in `uses` reaches past the application, as
[what a bundle may use](loader.md#what-a-bundle-may-use) lists, such as `network:internet`; Doom's
sheet asks only about `/Home/Doom`. A file a person picks in a [file dialog](ui/files.md#dialogs) is
added as it is chosen. The same
bundle started from a terminal sees what the terminal does, and so does one opened anywhere but
`/User/Apps`, such as in its build directory, and that one is given no data directory.

## Ports

Software that is not part of the OS is built outside this repository against the SDK
and installed as a bundle on the user volume. Everything in this repository, including
`ports/`, remains part of the OS.

Third-party software, starting with Doom, is built in a separate repository,
`DesktopOS-Ports`, checked out beside this one. Its `ports.py` takes the SDK from
`../DesktopOS/out/<arch>/sdk` by default, builds each port with upstream's
own build system where it can, carrying changes to upstream as patch files, and stages
bundles into its `out/<arch>`, each with the `Manifest.json` declaring
what its program uses (see [bundles](loader.md#application-bundles)). Its README
describes the commands and the recipe interface. `ports.py install` replaces a bundle in a data volume of the OS build
it used, `out/<arch>/production/Data.img` unless told otherwise, through `tools/mkdesktopfs.py --update` (see
[storage.md](../services/storage.md#adding-files-from-the-host)).

`ports.py build --all --arch all` is how an OS change that breaks a port is found. The
suite does not build ports.
