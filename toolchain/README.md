# Toolchain

The system is compiled and linked by clang, lld and the LLVM binary tools built from
[external/llvm-project](../external/llvm-project), the same submodule the runtimes
(libc++, libc++abi, libunwind, compiler-rt and the kernel's llvm-libc) are compiled from.
[tools/toolchain.py](../tools/toolchain.py) builds them, then [rustc and cargo](#rust)
against the same LLVM, and then [Go](#go):

```bash
tools/toolchain.py build
```

It needs CMake, Ninja and a host C++ compiler: Xcode's on a Mac, and on Linux clang and lld where
they are installed, or else the system's own. The number of links it runs at once follows the
machine's memory ([tools/parallelism.py](../tools/parallelism.py)), since each link of LLVM takes
several gigabytes. Where `PATH` has no capnp compiler of the version in `external/capnproto`, it
builds one first, in `build/toolchain/capnp`, which the system's build uses.
The first build compiles clang and lld for both target architectures; later builds
recompile only what changed. The result is installed in `build/toolchain/install/`, which
the [cross files](../cross) name relative to themselves. The installed tools find what they
need relative to themselves, so the directory can move with the checkout; the builds beside
`install/` cannot, and `tools/toolchain.py` builds one made elsewhere again from nothing the
next time it needs it.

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
`tools/toolchain.py` to a sparse git worktree of the submodule at `build/toolchain/src`, so
the submodule itself stays the upstream revision. They are committed there with `git am` on top
of the submodule's revision. Applying them again, which
a changed patch or a moved submodule does, keeps the modification time of every file that
comes out the same, so only what includes a changed file rebuilds. To change a patch, edit
`build/toolchain/src`, commit there and export the commits after the revision over the patch
files:

```bash
tools/toolchain.py save llvm
```

`save` writes each commit as a patch holding its subject, message and diff, without the author,
date and place in the series `git format-patch` puts in its headers, so adding or changing a patch
leaves the others' files as they were; the repository's history records who changed what. A
patch without those headers is committed as `toolchain.py`'s at a fixed date, so the same patch
makes the same commit. `save` replaces the whole directory, so reordering, squashing and dropping
commits carry over. The other series are saved the same way.

Preparing the worktree again refuses to run over uncommitted changes there, but not over
commits that were never exported.

| Patch | What it does |
|---|---|
| [0001](patches/llvm/0001-Add-the-DesktopOS-target.patch) | Adds the `desktopos` OS to LLVM's triples, the predefined macros `__desktopos__`, `__unix__`, `__unix` and (in GNU modes) `unix`, and a clang driver for it. See [The target](#the-target). |
| [0002](patches/llvm/0002-Make-DesktopOS-programs-position-independent-by-defa.patch) | Makes the driver compile and link programs as position-independent executables by default, and place a `-no-pie` program above 4 GB. |
| [0003](patches/llvm/0003-Link-DesktopOS-images-with-z-now.patch) | Makes the driver link every program and shared object with `-z now`. See [address randomization](../library/address-randomization.md#security). |

## Keeping it current

`tools/toolchain.py build` records what it built from in
`build/toolchain/install/toolchain.json`: the submodule revision, a hash of the patches and
one of its own configuration. Configuring a build directory runs
[check-toolchain.py](../tools/check-toolchain.py), which refuses a toolchain that is
missing or no longer matches, and any tool the cross file names from somewhere else. After
moving the submodule or editing a patch, build the toolchain again and reconfigure.

Changing the compiler does not rebuild a configured directory by itself, since Meson
records the compiler when it configures: `meson setup --wipe build/<arch>` does.

## The target

`desktopos` is an operating system in LLVM's triples. For it, clang:

- predefines `__desktopos__`, `__ELF__`, the `unix` family (`__unix__`, `__unix` and, in GNU
  language modes, `unix`) and, with `-pthread`, `_REENTRANT`;
- searches a sysroot's `include/c++/v1` (libc++), then its own headers, then the sysroot's
  `include/`, and links against the sysroot's `lib/`;
- links with ld.lld, 4 KB pages, an `.eh_frame_hdr`, `-z now`, which puts `.got.plt` inside
  `PT_GNU_RELRO` since the Loader binds everything before a program runs, and no program
  interpreter: a program is a position-independent executable, and gets the startup archive
  `libbase-dynamic.a`, then `libbase-cpp`, `libc++`, `libbase` and compiler-rt's builtins,
  the libraries a shared library records only if it uses them;
- with `-no-pie`, places a program at `0x100010000`, above the low 4 GB every process keeps
  unmapped ([gap 9](../kernel/memory/large-reservations-proposal.md#9-the-low-4-gb-is-unmappable)),
  and has lld generate its LTO code position-independent, since x86-64 code for a fixed
  address uses 32-bit absolute addresses, which cannot reach above 4 GB; objects compiled
  `-fno-pic` without LTO still cannot be linked there on x86-64;
- refuses `-static` and `-stdlib=libstdc++`, and defaults to asynchronous unwind tables and
  position-independent executables (`-fPIE`, `-pie`), as the system's own programs are
  built.

The ABI is the bare-metal target's: the two predefine the same types, sizes and alignments,
differing only in the macros above. User space is compiled for it; the tree still names its
include roots and links each image with ld.lld itself, so the driver's defaults matter to
[the SDK](../library/sdk.md), which is laid out as such a sysroot. The kernel and the EFI
loader stay on the bare-metal triples (`x86_64-pc-elf`, `aarch64-unknown-elf`), since
nothing about a user-space environment applies to them.

## The debugger

The debugger is built from a second worktree, `build/toolchain/lldb-src`, with the
compiler's patches and then [patches/lldb](patches/lldb). `tools/toolchain.py build`
prepares it, and `tools/toolchain.py prepare` prepares both worktrees without building
anything. Two programs are built from it:

- **`lldb-server`**, for DesktopOS. The system build cross-compiles it against its own SDK, as
  [ports/lldb](../ports/lldb/README.md) describes, and refuses to while
  `tools/toolchain.py check --lldb` says the worktree is stale.
- **`lldb`**, for the build machine, which [tools/lldb.py](../tools/lldb.py) runs. `tools/toolchain.py
  lldb` builds it in `build/toolchain/lldb-host`, as a standalone build of lldb alone, linked
  with the LLVM and clang libraries `build/toolchain/llvm` built for the compiler. It needs the
  compiler to be current, since those libraries and the worktree must be the same revision. It
  uses the build machine's own libedit, curses and libxml2, the last of which reads the server's library
  list, and has no Python: commands are lldb's own. It builds only the `lldb` target, so not
  `debugserver`, which debugging DesktopOS does not need. `build/toolchain/lldb-host/lldb.json`
  records what it was built from, and `tools/lldb.py` says when that is behind the worktree or
  the compiler. On 2026-10-18, on a 10-core Mac with 16 GB, its first build took about 4
  minutes with `--jobs 8`, and it takes 182 MB.

It is a worktree of its own so that the debugger's patches, which teach LLVM's support
library and lldb about DesktopOS, never touch a file the compiler
is built from. For the same reason neither they nor its sparse checkout are part of what
`toolchain.json` records, so changing them leaves the compiler, and Rust built against it,
current. `build/toolchain/lldb-source.json` records what the worktree was prepared from.

The compiler's patches end at the worktree's `refs/worktree/compiler`, and the debugger's
follow it. To change one, commit in `build/toolchain/lldb-src` and export the commits after
that ref:

```bash
tools/toolchain.py save lldb
```

| Patch | What it does |
|---|---|
| [0001](patches/lldb/0001-Port-LLVM-s-support-library-to-DesktopOS.patch) | Builds LLVM's support library for DesktopOS: `_GNU_SOURCE` with mlibc as with glibc, `<endian.h>`, the program's path from `AT_EXECFN`, and local file systems. |
| [0002](patches/lldb/0002-Port-lldb-server-to-DesktopOS.patch) | lldb's host layer for DesktopOS and a process plugin on its exception channels and suspension, which also attaches to a crash the crash reporter hands over. See [ports/lldb](../ports/lldb/README.md). |
| [0003](patches/lldb/0003-Teach-lldb-s-client-about-DesktopOS.patch) | lldb as a client debugging DesktopOS: a dynamic loader that loads the objects the server lists, the x86-64 System V ABI, and the generic signal numbers. See [ports/lldb](../ports/lldb/README.md#the-client). |

## Rust

After LLVM, `tools/toolchain.py build` builds rustc and cargo and installs them in the
same `build/toolchain/install/`, with the standard library for the build machine and for
both DesktopOS targets under `lib/rustlib/`. It also installs rustc's own libraries and the
standard library's source, for builds that drive the compiler or compile the standard
library themselves, as [Chromium's](#for-chromium) does.

- **Source.** The release's source archive, `rustc-<version>-src.tar.xz` from
  static.rust-lang.org, pinned by version and SHA-256 in `tools/toolchain.py`. It is not a
  submodule: Rust's repository has submodules of its own, its copies of LLVM and GCC among
  them, which a `git submodule update --recursive` would fetch. The
  archive carries what the build uses and the crates it depends on (`vendor/`), so the build
  fetches nothing else but the previous release's compiler, which Rust's bootstrap builds
  with.
- **Patches.** The archive is extracted to `build/toolchain/rust-src`, without Rust's copy of
  LLVM and its test suite but for the examples the compiler's documentation of its attributes
  includes, as a git repository whose first commit, tagged `upstream`, is the release, and whose
  later commits are [patches/rust](patches/rust), applied with `git am`.
  `vendor/` is not tracked. It is extracted again whenever the release or a patch changes.
- **libc.** The standard library binds the C library through [the libc crate](#the-libc-crate),
  which its workspace takes from `library/libc`, a link `tools/toolchain.py` makes to
  `build/toolchain/libc-src`.
- **LLVM.** rustc links the LLVM libraries of `build/toolchain/llvm` through that build's
  `llvm-config`, which `tools/toolchain.py` builds but does not install. So rustc's code
  generator is the same revision as clang's, and it knows the DesktopOS triples. rustc strips
  the build machine's programs with `rust-objcopy` from its own sysroot, which is a link to the
  toolchain's `llvm-objcopy`.
- **Build.** Two stages, from `build/toolchain/rust/bootstrap.toml`, which `tools/toolchain.py`
  writes, as Rust's own releases are built: the previous release compiles a compiler, which
  compiles the compiler that is installed. Cargo and `rustc-dev` are the tools. With
  `remap-debuginfo`, the standard library names its files `/rustc/<commit>/library/...` in its
  panics and debug data, as Rust's releases do, rather than by where the source was extracted.
  What a crate compiles from it names the sysroot's copy of the source instead, unless that
  directory is remapped, as `desktop-cargo` does ([file names](../library/sdk.md#file-names)).

What it built from is recorded in `build/toolchain/install/rust.json`, apart from
`toolchain.json`, so building Rust or changing its patches leaves build directories
configured against the C toolchain current. It is built again when LLVM or the libc crate
changes. `tools/toolchain.py check --rust` says whether it is current, and a test build's
configure requires it, since a test build builds the
[SDK's Rust fixture](../library/sdk.md#keeping-it-honest) and the libc crate's check.

On 2026-10-25, on a 10-core M4 Mac mini with 16 GB, with LLVM already built,
`tools/toolchain.py build --jobs 8` built both of Rust's stages in 9.5 minutes. It downloads
253 MB, extracts 2.8 GB and builds 6.4 GB in `build/toolchain/rust`. Installed,
`lib/rustlib/aarch64-apple-darwin`, which holds `rustc-dev` and the build machine's standard
library, is 750 MB.

To change a patch, commit in `build/toolchain/rust-src` and export every commit after the
release over the patch files. Preparing the source again, which a changed patch or release
does, refuses to run over uncommitted changes there, but not over commits that were never
exported:

```bash
tools/toolchain.py save rust
```

| Patch | What it does |
|---|---|
| [0001](patches/rust/0001-Add-the-DesktopOS-targets.patch) | Adds `x86_64-unknown-desktopos` and `aarch64-unknown-desktopos`. See below. |
| [0002](patches/rust/0002-Take-libc-from-the-DesktopOS-worktree.patch) | Patches the standard library's libc to `library/libc`, the crate with DesktopOS's module. |
| [0003](patches/rust/0003-Port-the-standard-library-to-DesktopOS.patch) | Ports the standard library. See [The standard library](#the-standard-library). |
| [0004](patches/rust/0004-Link-DesktopOS-programs-as-position-independent-exec.patch) | Links programs as position-independent executables. |

### For Chromium

Two parts of the installation are there for builds like Chromium's, which compile the standard
library from source and run a program of their own as a compiler:

- **`rustc-dev`**, the compiler's libraries (`rustc_driver`, `rustc_middle` and the rest) under
  `lib/rustlib/<host>/lib`, which a program that drives rustc links, as Crubit's
  `cc_bindings_from_rs` does. Such a program uses rustc's unstable internals, so it builds only
  with the same compiler, and with `RUSTC_BOOTSTRAP=1`. A compiler reads only the crates a
  compiler of its own version wrote, and `rustc-dev` is what the first stage compiled, so the
  installed compiler is the second stage, which the first stage compiled too.
- **The standard library's source**, `lib/rustlib/src/rust/library`: the `library` workspace with
  the patches applied, its vendored crates in `library/vendor`, and the libc crate with
  DesktopOS's module in place of the link to it. It is where Rust's `rust-src` component puts
  the same files, which `tools/toolchain.py` copies itself, since that component vendors the
  crates again and takes libunwind from Rust's copy of LLVM, which is not extracted.

### The Rust targets

The Rust targets have the same names as clang's, and the same `target_os`, `desktopos`.
They are in the `unix` family, with no `target_env`. For them, rustc:

- links with `desktop-cc`, the [SDK's driver](../library/sdk.md#the-compiler-driver), by
  default, so a build names the SDK's copy as the linker, and does not pass
  `-nodefaultlibs`, so the driver adds the startup archive and the base libraries every
  program links;
- compiles position-independent objects and links programs as position-independent
  executables, as the system's own are, with full RELRO and no run path;
- builds shared libraries as `cdylib`s only, exporting a C ABI, so the standard library is an
  rlib and every program links it statically;
- compiles for the system's baselines: `x86-64-v3`, and `armv8-a` without outline atomics,
  which would need a run-time check nothing here supplies.

### The standard library

DesktopOS is a Unix built on mlibc, so `std` takes its Unix paths, with these choices:

- errno is `__errno_location`, randomness `getentropy`, and the processor count
  `sysconf(_SC_NPROCESSORS_ONLN)`;
- `env::current_exe` is the `AT_EXECFN` the Loader passes, the path it found the program at;
- `thread::Builder::name` names the thread with `pthread_setname_np`, as on Linux, cut to
  the 63 bytes the [C library](../library/README.md#the-c-library) takes, so `ps` and crash
  reports show it;
- unwinding is libunwind's, which is in libbase, so nothing more is linked for it;
- a process is only ever started anew, with `posix_spawn`: there is no `fork` and no `exec`.
  As on tvOS and watchOS, a `Command` that `posix_spawn` cannot run, one with a `pre_exec`
  closure or a user, group or root to change to, fails with `Unsupported`, and so does
  `CommandExt::exec`. A working directory is set with
  `posix_spawn_file_actions_addchdir`.

`std::os::desktopos` has `fs::MetadataExt` and the raw types. `std::os::unix` works as on
any Unix.

### The libc crate

The libc crate is [external/rust-libc](../external/rust-libc), at a 0.2 release, with the
DesktopOS module as [patches/libc](patches/libc), applied with `git am` to a worktree of the
submodule at `build/toolchain/libc-src`. Change it as Rust's patches are changed, exporting
every commit after the submodule's revision:

```bash
tools/toolchain.py save libc
```

`src/unix/desktopos` follows the SDK's headers, which are Linux's numbers and layouts per
architecture (mlibc's abi-bits) and mlibc's own for the pthread types, `fd_set`, `FILE` and
the rest. The constants were evaluated from the headers for both architectures rather than
transcribed. The module links nothing: the SDK's driver adds libbase to every image.

The SDK exports it as `share/rust/libc`, which [`desktop-cargo`](../library/sdk.md#rust) puts in
place of crates.io's libc. [libc-test](libc-test) checks that copy. It is a cargo package whose
build script runs ctest: ctest expands the crate for the target and writes a C file from the headers, which `desktop-cc`
compiles, and a Rust file, and the program the two make compares every type's size and
alignment, every field's offset, size and type, every constant's value and every function's
address. A test build builds it as `LibcTest`, and the suite runs it on both architectures. The
few items it leaves out are listed in its [build script](libc-test/build.rs), each with its
reason.

### Vendored crates

The tree's own cargo packages, listed in `tools/toolchain.py`, build offline. Their crates.io
dependencies (ctest's, for the libc check, and libc itself) are vendored into
`build/toolchain/crates` by `tools/toolchain.py build`, from each package's `Cargo.lock`, with
libc replaced by `build/toolchain/libc-src` as [the SDK describes](../library/sdk.md#rust), and
[build-with-cargo.py](../tools/build-with-cargo.py) builds against that directory with the SDK's
`desktop-cargo`. A changed lock file or libc makes `check --rust` ask for the toolchain to be
built again.

## bindgen

`tools/toolchain.py bindgen` builds [bindgen](https://github.com/rust-lang/rust-bindgen), which
writes Rust bindings to C and C++ headers, for ports whose build runs it: Chromium's GN build
binds C++ headers for the Rust crates it links, V8's included. It parses headers with libclang,
which has to know the DesktopOS targets, so both come from the compiler's build:

- **libclang** is the `libclang` target of `build/toolchain/llvm`, which leaves clang and
  everything `toolchain.json` records as they are.
- **bindgen** is crates.io's `bindgen-cli` at `BINDGEN_VERSION` in `tools/toolchain.py`, 0.73.2,
  the release Chromium 156 builds, compiled by the toolchain's cargo and rustc from the lock file
  the crate ships. It loads libclang when it runs, from `LIBCLANG_PATH`.

They are installed beside rustc, as `bin/bindgen` and `lib/libclang.dylib` in
`build/toolchain/install`, the layout Chromium's `rust_bindgen_root` names, and recorded in
`build/toolchain/install/bindgen.json`. `tools/toolchain.py check --bindgen` says when the
compiler, Rust or the release has changed since. There is no `rustfmt`, so the ports repository's
patch to Chromium's build leaves bindings unformatted.

Nothing builds them by default, since the system's own build does not use them. On 2026-10-21, on
a 10-core Mac with 16 GB, `tools/toolchain.py bindgen --jobs 8` took 46 seconds with the compiler
already built, and the first run fetches bindgen-cli's crates through cargo's registry cache.

## Go

`tools/toolchain.py go`, which `build` also runs last, builds Go's own toolchain, the `gc` compiler,
linker and standard library, with a port to DesktopOS: `GOOS=desktopos`, for `GOARCH=arm64` and
`amd64`. It is installed as `build/toolchain/install/go`, a Go root the SDK's
[`desktop-go`](../library/sdk.md#go) runs. Go programs are cross-compiled on the build machine; the `go`
command does not run on DesktopOS. What is still to come is in [go-proposal.md](go-proposal.md).

- **Source.** The release's source archive, `go<version>.src.tar.gz` from go.dev, pinned by version
  and SHA-256 in `tools/toolchain.py`, extracted to `build/toolchain/go-src` as a git repository
  whose first commit, tagged `upstream`, is the release, with [patches/go](patches/go) applied with
  `git am`, as Rust's are.
- **Bootstrap.** Go is built by an earlier Go: the same release's build for the build machine, pinned the
  same way and extracted to `build/toolchain/go-bootstrap`, which is at least as new as any
  release Go asks to be built with.
- **Build.** `make.bash`, in an environment without the caller's Go settings and with a build cache
  of its own, `build/toolchain/go-cache`; the tree is then copied to `install/go`. What it built
  from is recorded in `build/toolchain/install/go.json`, apart from `toolchain.json`, and
  `tools/toolchain.py check --go` says whether it is current, which configuring a build directory
  requires, since the SDK runs it and the test media hold its fixture. Go uses nothing of LLVM's,
  so rebuilding LLVM leaves it current.

On 2026-11-25, on a 10-core M4 Mac mini with 16 GB, `tools/toolchain.py go` took 54 seconds with the
source and bootstrap already downloaded, and the installed tree is 272 MB.

To change a patch, commit in `build/toolchain/go-src` and export every commit after the release
over the patch files. Preparing the source again refuses to run over uncommitted changes there, but
not over commits that were never exported:

```bash
tools/toolchain.py save go
```

Working on the port, run `make.bash` in `build/toolchain/go-src/src` with `GOROOT_BOOTSTRAP` naming
`build/toolchain/go-bootstrap` when the toolchain itself changed, and set `DESKTOP_GO_ROOT` to
`build/toolchain/go-src`: `desktop-go` and the SDK fixture then use that tree without installing it,
and configuring does not ask for the installed one to be current.
Ninja does not see that tree, so delete `build/<arch>/GoFixture` to have the fixture built again.

| Patch | What it does |
|---|---|
| [0001](patches/go/0001-Add-the-desktopos-GOOS-to-the-toolchain.patch) | Adds `desktopos` to Go's systems, in the `unix` family, and teaches the toolchain to link it: always externally, as a position-independent executable, with the C library's calls left for the C linker. See [linking](#linking). |
| [0002](patches/go/0002-Port-the-runtime-to-DesktopOS.patch) | Ports the runtime and `runtime/cgo`. See [the runtime](#the-runtime) and [cgo](#cgo). |
| [0003](patches/go/0003-Port-syscall-and-os-to-DesktopOS.patch) | Ports `syscall`, `internal/syscall/unix`, `internal/poll` and `os`. See [the standard library](#the-standard-library). |
| [0004](patches/go/0004-Port-net-crypto-and-archive-tar-to-DesktopOS.patch) | Ports `net`, its cgo resolver among it, `crypto/x509`'s and `crypto/rand`'s sources and `archive/tar`. |

### Calling the system

Files, directories, pipes, sockets and processes are the C library's work, done through services,
rather than the kernel's, and the kernel's call numbers change with each of its builds
([systemcall.h](../common-include/base/system/systemcall.h)). So Go calls `libbase.so` by name, as
its ports to OpenBSD and macOS call their C libraries: each function is a `//go:cgo_import_dynamic`
import and an assembly trampoline, which the runtime calls on the system stack (`libcCall`). The
kernel's own calls the runtime needs, futexes, attention, suspension and thread state, are the
`__desktop_<name>` exports `tools/syscalls.py` generates for them, bound the same way.

mlibc's headers carry Linux's numbers and layouts, so the `syscall` package's API is Linux's where
DesktopOS has the call, and its tables are generated from the SDK's headers rather than written:
[tools/go-tables.py](../tools/go-tables.py) runs `cgo -godefs` through `desktop-cc` over
`syscall/types_desktopos.go` and over the names of Linux's constants that the headers define, and
Go's own `mksyscall.pl` (given a `-desktopos` mode) and `mkasm.go` over the `//sys` lines of
`syscall/syscall_desktopos.go`. Run it in the prepared source after changing either, or after the
headers change, then commit there and export the patches.

### Linking

Every program is linked by the SDK's `desktop-cc` (`internal/platform.MustLinkExternal`), because
mlibc's startup and the `__dlapi_*` hooks are in the startup archive every program links
([runtime support](../library/loader.md#runtime-support-inside-the-process)), and that archive is
ThinLTO bitcode, which Go's own linker cannot read. The C startup calls the runtime's `main`. Programs
are position-independent (`internal/platform.DefaultPIE`) with no `PT_INTERP`, linked `-z now`, as
the system's are. External linking does not pull in `runtime/cgo` for `desktopos`, since the runtime
starts its threads and finds its thread-local storage through the C library itself; a program
links it only when it or a package it imports uses [cgo](#cgo).

`desktop-cc` keeps Go's `.go.buildinfo` and `.note.go.buildid` sections, so `go version -m` reads a
program. Go links in a temporary directory, so the `.dbg` file `desktop-cc` writes beside an image is
lost; a Go program carries its own symbols for its tracebacks.

### The runtime

- **Threads.** Each M is a pthread, so it has mlibc's control block and the thread pointer stays the
  C library's, and its stack is the one the C library allocated. The current goroutine is in an
  initial-exec TLS variable of the program, which lld relaxes to local-exec. Calls into the C library
  use a larger stack guard, as on OpenBSD. An M whose goroutine ends while locked to it returns from
  its thread's start routine, which ends the thread.
- **Memory** is `mmap`, `munmap` and `madvise` through the C library, whose anonymous mappings are in
  its one reservation ([the C library](../library/README.md#the-c-library)); Go's address hints fall
  outside it and are dropped.
- **Locks** are the kernel's futexes, whose waits take a deadline on the monotonic clock
  `clock_gettime` reads.
- **Faults.** The C library's `sigaction` serves `SIGSEGV`, `SIGBUS`, `SIGFPE`, `SIGILL` and
  `SIGTRAP` ([exceptions](../kernel/exceptions.md#the-c-library)): Go's handler runs on the faulting
  thread, on its signal stack, with Linux's context, and the thread resumes from what the handler
  left, so a nil dereference becomes a panic. Only these five get Go's handler.
- **Crash reports.** Standard error is a channel written under the file layer's locks, which a fault
  inside that layer leaves held. So what the runtime prints while crashing also goes to the kernel's
  debug port (`debugWrite`), and a fault's report, printed on the signal stack, goes only there.
- **Asynchronous signals.** An interrupt, a request to terminate, a hang-up, a window change, an
  alarm, a child that ended and a request to stop are [attention](../kernel/attention.md) events,
  which nothing delivers to a thread. They keep the kernel's default action, so Ctrl-C ends a busy Go
  program as it ends a C one, until `os/signal` asks for one: the runtime then claims it from the C
  library ([the C library](../kernel/attention.md#the-c-library)), which has the kernel catch it and
  takes none of it itself, whatever a thread's mask or C code's `sigaction` says, and a thread of the
  runtime's, started at the first request, waits on the attention object and passes each event it
  takes to `os/signal`. Other signals arrive only when the program raises them. The masks the
  runtime sets never change whether a thread holds an attention signal: the C library takes an
  unclaimed event that any thread holds, even one that has ended, at its own blocking calls, so a
  held interrupt would end a program only once some thread reached one.
- **Preemption.** Nothing interrupts a thread with a signal, but a thread may suspend another of its
  process and read and write its registers
  ([suspension](../kernel/exceptions.md#suspension-and-thread-state)). `preemptM` suspends the M's
  thread, through a handle each M opens to itself, and if it is at an asynchronous safe point makes
  it call `asyncPreempt`, as Go's Windows port does. A thread stopped in the C library is never at a
  safe point and resumes as it was.
- **The network poller** is Linux's, over the C library's epoll and `eventfd`. An edge-triggered
  registration there reports a readiness bit rising, not more data arriving; Go waits only after
  `EAGAIN`, so it does not need more.
- **Processor features** on arm64 come from `AT_HWCAP`, as on Linux, since the ID registers trap at
  EL0. `os.Executable` is `AT_EXECFN`. Randomness is `getentropy`.

### The standard library

- **Processes** start with `posix_spawn`: there is no `fork` and no `exec`. `os/exec` and
  `syscall.ForkExec` give the child the descriptors `ProcAttr.Files` names and its working directory.
  `SysProcAttr` has Linux's common fields so programs compile, but only `Setpgid` with a `Pgid` of
  zero, which every process already is, and `Noctty` are accepted; the rest fail with `EOPNOTSUPP`.
  `syscall.Exec` fails with `ENOSYS`.
- **Files and directories** go through the `*at` calls; a directory is read with `posix_getdents`,
  which writes Linux's records.
- **Names** are resolved by the C library's `getaddrinfo` in a program built with cgo, as on macOS, so
  it finds the [names in tunnels](../services/network.md#names-in-tunnels). Without cgo, and for the
  lookups `getaddrinfo` does not do, such as MX records, Go's own resolver uses the `/etc/resolv.conf`
  and `/etc/hosts` PosixFs serves ([settings files](../services/files.md#settings-files)), which
  cannot say which servers know which names.
- **Time zones** come from `/etc/localtime` and `/usr/share/zoneinfo`, which name the installed
  database ([time zones](../services/time.md#the-database)).
- **Root certificates** are `/Desktop/Data/ssl/cert.pem`, the trust store the system's OpenSSL reads.

Limitations:

- `syscall.Syscall` and its relatives fail with `ENOSYS`: there is no call by number.
- CPU profiling has no source of samples: `ITIMER_PROF` is not implemented.
- `net.Interfaces` has what the C library's `if_nameindex` and `getifaddrs` give: names, indexes,
  addresses and flags. An interface has no MTU and no hardware address, one with no address has no
  flags, and the multicast groups an interface has joined are not listed.
- `syscall.EpollEvent` on arm64 is aligned to 4 bytes where the C library's `epoll_event` is aligned
  to 8, so a test build's undefined-behavior checks can trap in `syscall.EpollCtl`; the runtime's own
  poller uses an aligned copy.

### cgo

Go 1.27's `runtime/cgo` for Unix serves `desktopos` with one change: the stack bounds of a thread
come from `pthread_getattr_np`, which mlibc has. `desktop-cc` compiles a package's C, and the runtime
then starts its threads through `runtime/cgo`'s `pthread_create` and calls into C as it calls into
the C library, on the thread's system stack. A thread the C library started calls into Go on an
extra M, which stays bound to the thread until it ends.

[`desktop-go`](../library/sdk.md#go) builds with cgo unless `CGO_ENABLED=0` says otherwise, as `go`
does on a system with a C compiler, so `net` and `os/user` use their cgo implementations, which link
`runtime/cgo` into most programs. `net`'s calls `getaddrinfo` and `getnameinfo`, but the C library
has no `res_search`, so a CNAME lookup it is asked for fails there and falls back to Go's resolver.

`GoFixture`, built by [build-with-go.py](../tools/build-with-go.py) with cgo and again without,
checks the runtime and standard library in the suite; see
[keeping it honest](../library/sdk.md#keeping-it-honest).

### golang.org/x/sys

Most Go programs reach the C library through `golang.org/x/sys/unix` rather than `syscall`. It is
[external/go-sys](../external/go-sys), at a release, which `X_SYS_RELEASE` in
[mksdk.py](../tools/mksdk.py) records since a clone's submodules have no tags (move the two
together), with DesktopOS's files as
[patches/x-sys](patches/x-sys), applied with `git am` to a worktree of the submodule at
`build/toolchain/x-sys-src`, which `tools/toolchain.py go` prepares and `check --go` requires to be
current. The SDK exports its `unix`, `cpu` and `execabs` packages as `share/go/x-sys`, and its
release as `desktop-sdk.json`'s `go.x-sys`, which a [Go port](../library/sdk.md#go) puts in place of
the release it vendors. Change it as the libc crate is changed, exporting every commit after the
submodule's revision:

```bash
tools/toolchain.py save x-sys
```

`unix` calls `libbase.so` by name through the runtime's `syscall.syscall` and its relatives, as it
does on darwin and OpenBSD, and its API is Linux's where the C library has the function, as the
`syscall` package's is. `syscall_desktopos.go` binds each function, and
[tools/go-tables.py](../tools/go-tables.py) `--x-sys build/toolchain/x-sys-src` generates the rest from
the SDK's headers with the package's own generators: the types from `types_desktopos.go`, the
constants of Linux's tables that the headers define, and the calls, through `mksyscall.go`'s
`desktopos` mode, after checking that `libbase.so` exports every function bound. Run it after
changing either file or the headers, then commit in the worktree and export the patch.

Where it differs from Linux's:

- `Syscall` and its relatives fail with `ENOSYS`: there is no call by number.
- There is no `Statfs`; `Statvfs` and `Fstatvfs` describe a volume.
- `Msghdr`'s `Iovlen` and `Controllen` and `Cmsghdr`'s `Len` are 32 bits wide, as the C library's
  are; Linux's are 64.
- `Termios` has 32 control characters, as the C library's does. `TCGETS` and `TCSETS` read and set
  a terminal's mode ([pseudoterminals](../services/terminal.md)).
- `Mkfifo` and `Mkfifoat` are the C library's, which has no named pipes, and fail with `ENOSYS`.
- `Getrandom` reads the kernel's generator through `getentropy` and ignores its flags.
- `cpu` reports only the baseline features on arm64: it reads neither `AT_HWCAP` nor the ID
  registers there.
- What the C library does not have is absent, such as inotify, `timerfd`, `signalfd`, `prctl`,
  `ptrace`, extended attributes and namespaces.
- `EpollEvent` on arm64 is aligned to 4 bytes, as Linux's is, where the C library's `epoll_event` is
  aligned to 8; see [the standard library](#the-standard-library).

`XSysTest`, which [build-x-sys-test.py](../tools/build-x-sys-test.py) builds from
[x-sys-test](x-sys-test) with the SDK's copy, checks it in the suite on both architectures, as
`LibcTest` checks the libc crate: what it generates from the package compares every constant with
the headers through cgo, every type's size, alignment and named fields with the C type it was
generated from, and every bound function with what `libbase.so` exports, and its own checks call
the package for files, directories, pipes, polling, memory, processes, sockets, clocks and
randomness.
