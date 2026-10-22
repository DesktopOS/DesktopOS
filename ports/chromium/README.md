# Chromium port: proposed scope and gaps

Status: proposal, with the [build decisions](#decisions-before-the-first-build) settled on
2026-10-21. Upstream links are to the pinned release. The OS facts below were checked against the
tree on 2026-10-21. V8's `d8` builds for DesktopOS x86_64 and runs in QEMU, as the ports
repository's [v8 port](../../../DesktopOS-Ports/v8/README.md) describes; that port carries the
`desktopos` GN toolchain and V8's DesktopOS platform. The milestones below describe proposed work,
not supported functionality.

Porting Chromium means adding a browser-class application platform to DesktopOS. Most of the
work is below the web engine: Chromium's process, memory, IPC, networking and graphics
integration, plus the operating-system facilities they depend on. Electron is a later layer over
the same port, adding Node.js and its main-process APIs; it is covered
[at the end](#electron-on-top).

## Target and approach

Start with a source port for x86_64 in QEMU; the Chromium steps build for x86_64 alone until
that changes, and aarch64 follows. Keep the shared OS contracts portable and run their existing
tests on both architectures. Linux Chromium binaries would not be
compatible just because DesktopOS uses ELF and provides some POSIX APIs.

Three levels of compatibility keep the scope explicit:

1. **Demonstration:** `content_shell` renders a local page in one software-rendered window, with
   a separate renderer process. A trusted offline test can precede a finished sandbox.
2. **Usable browser:** HTTPS, persistent profiles, clipboard and dialogs, multiple windows,
   reliable child processes, renderer isolation and an installation format.
3. **Broader compatibility:** acceleration, media, accessibility, desktop integrations, Electron,
   and an ongoing security update process.

| Strategy | Scope and tradeoff |
|---|---|
| Native DesktopOS target — proposed | Add OS backends in Chromium, V8 and PartitionAlloc, modeled on Chromium's [Fuchsia port](#fuchsia-as-the-template); use native channels, pagesets and the Compositor. Extend reusable libc facilities where their semantics fit. Preserves the OS architecture but requires maintaining a new platform across several upstream projects. |
| Reuse the Linux source paths | Implement a much larger POSIX/Linux compatibility surface (fork, asynchronous signals, `/proc`, eventfd, inotify) and port the selected Linux desktop libraries. This can reduce some upstream changes, but Linux-specific process, IPC, sandbox and device assumptions remain. Defining a Linux build flag does not supply those contracts. |
| Linux binary compatibility | Add the Linux syscall ABI, dynamic loader/library environment and desktop services expected by distributed binaries. This is a separate OS compatibility project, substantially beyond a source port. |

A native Ozone backend is a suitable window-system boundary. Ozone abstracts input, windows,
displays and rendering surfaces; it does not abstract all of Chromium's OS dependencies. Wayland
is an alternative if running other Wayland clients is also a goal, but would add a
server/protocol integration project. See Chromium's
[Ozone overview](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.47/docs/ozone_overview.md).
The [native UI architecture](../../library/ui.md) describes the window, input, rendering and
desktop-service foundations the system's own framework uses.

### Fuchsia as the template

Fuchsia is the one platform upstream Chromium supports that is built, as DesktopOS is, on
handles, channels, memory objects and address-space reservations rather than descriptors,
`fork` and signals. Its backends are the closest starting point for each native one:

| Area | Fuchsia implementation | DesktopOS counterpart |
|---|---|---|
| Process launch | [launch_fuchsia.cc](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.47/base/process/launch_fuchsia.cc): `LaunchOptions::handles_to_transfer` hands each child its handles at creation | `Loader.launch`'s `handles`, which the child takes with `takeStartupHandle` ([handles at launch](../../library/loader.md#handles-at-launch)) |
| Mojo transport | [channel_fuchsia.cc](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.47/mojo/core/channel_fuchsia.cc) over Zircon channels | [Channels](../../common-include/base/system/channel.h), which carry bytes and typed handles |
| Shared memory | [platform_shared_memory_region_fuchsia.cc](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.47/base/memory/platform_shared_memory_region_fuchsia.cc) over VMOs | [Pagesets](../../common-include/base/system/pageset.h) |
| Message pump | [message_pump_fuchsia.cc](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.47/base/message_loop/message_pump_fuchsia.cc) over a port | Ports and the [executor](../../library/executor.md) |
| V8 platform | [platform-fuchsia.cc](https://github.com/v8/v8/blob/392e44423f46d75904da712fadea4c7d5d97967f/src/base/platform/platform-fuchsia.cc) over child VMARs | Reservations; see [large reservations](../../kernel/memory/large-reservations-proposal.md) |
| PartitionAlloc pages | [page_allocator_internals_fuchsia.h](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.47/base/allocator/partition_allocator/src/partition_alloc/page_allocator_internals_fuchsia.h) | The same reservations |
| Crash capture | Crashpad's Fuchsia backend, over exception channels | [Exception channels and crash handlers](../../kernel/exceptions.md) |
| Sandbox | [sandbox/policy/fuchsia](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.47/sandbox/policy/fuchsia/) grants each child only the services it may use | A [restricted launch](../../library/loader.md#restricted-launch), which names exactly the services a child may open within its program's [declared use](../../library/loader.md#declared-use) |

Fuchsia's window and service integration (Flatland, FIDL, its component framework) does not
carry over; Ozone, the Compositor and Cap'n Proto services replace them. A new `target_os` with
`is_posix` set and these backends selected is a better fit than building as Fuchsia, which pulls
in the Fuchsia SDK.

## Decisions before the first build

Settled on 2026-10-21. The checks behind them were run on the 10-core, 16 GB Apple silicon Mac
(macOS 27.0.1, Xcode SDK 27.0) that builds the OS, in a throwaway V8 checkout.

- **Release: Chromium 156.0.8078.47**, the newest stable release
  ([Chromium Dash](https://chromiumdash.appspot.com/releases?platform=Linux), released
  2026-10-20), at `chromium/src` commit `1d17a2e2ee147bb7d6ae2ab6abdb3a2510c17775`. Its
  [DEPS](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.47/DEPS) fixes
  the rest: V8 15.6.75.19 (`392e44423f46d75904da712fadea4c7d5d97967f`), Skia
  `886e42fda11610a56dd1b22e8697e27f9d1e34f2` and BoringSSL
  `2ea3200c3a3ec176613ab7a0b9a4ffc6db846120`. Its own toolchain pins are clang
  `llvmorg-24-init-7747-g62397f8b` and Rust `1edd55dcfcd573872c727fa3e086369a71661ee0`, which
  the port does not use (see compilers below). The system's [Skia](../skia/README.md),
  [ICU](../icu/README.md) and [HarfBuzz](../harfbuzz/README.md) follow m149 for the native UI and
  need not move; Chromium builds its own copies regardless.
- **Checkout:** `gclient sync --no-history --shallow`, gclient's counterpart of the depth-one
  submodules. A standalone V8 at the pin checked out that way took 4.5 GB, 1.5 GB of it
  Chromium's prebuilt Rust toolchain and 394 MB its clang, which the port does not need and can
  leave out with `custom_deps`. A full Chromium checkout has not been measured; Chromium's
  [Linux instructions](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.47/docs/linux/build_instructions.md)
  ask for at least 100 GB free for checkout and build together. gclient checkouts are not
  submodules and their hooks write into them, so the port's checkout lives outside `external/`.
- **Build host: the Mac.** Chromium's GN restricts the host only for Android (Linux), Apple
  (Mac or Linux) and Fuchsia (Linux or Mac) targets (`build/config/BUILDCONFIG.gn`,
  `build/toolchain/fuchsia/BUILD.gn`); a new `target_os` brings its own toolchain and has no
  such check. Every host tool a desktop Chromium build runs (GN, Ninja, mksnapshot, Torque,
  protoc, the Python generators, gperf, bison, Node) already builds or ships for the Mac, since
  macOS Chromium is built there. A Linux machine would have to be x86-64, which the Linux
  instructions require, so a virtual machine on this Mac would be an unsupported arm64 host.
  Checked: V8's `d8` for `target_os="linux" target_cpu="arm64"` built from the Mac with
  `autoninja -C out/linux-arm64 -j 10 d8` in 23 min 42 s, its snapshot generated by a Mac
  `mksnapshot` and its Temporal support compiled from Rust; output 1.1 GB, `d8` 55 MB (34 MB
  stripped). The one gap was packaging: Chromium's clang for Mac hosts carries no Linux
  compiler-rt, which a DesktopOS build takes from the SDK instead. Disk is the constraint on
  this machine, which had 12 to 31 GB free of 460 GB during the checks: enough for V8, not for
  Chromium.
- **Compilers: the tree's clang and Rust**, through `clang_base_path` and
  `rust_sysroot_absolute`, with `clang_use_chrome_plugins = false`, so Rust's standard library
  is the toolchain's prebuilt one rather than one Chromium builds. Checked with LLVM 23.1.3 and
  Rust 1.99.0:
  - Clang built the same `d8` in 23 min 57 s. The only incompatibility was one warning flag
    clang 23 does not know, `-Wno-stringop-overread` (in `build/config/compiler/BUILD.gn` and
    V8's `BUILD.gn`), fatal under `-Werror`. Chromium beyond V8 may pass more.
  - GN links `lib/clang/<version>/lib/darwin/libclang_rt.osx.a` from `clang_base_path` into
    every Mac host program (`//build/config/clang:compiler_builtins`), and the tree's clang has
    no compiler-rt in its resource directory. The check borrowed Xcode's. Either
    `tools/toolchain.py` builds the Mac builtins, or the port's `build/` patch names another.
  - Rust built V8's crate graph for the Mac host, proc macros and build scripts included, with
    two adjustments: `RUSTC_BOOTSTRAP=1`, since Chromium's rules pass `-Z` options
    (`-Zallow-features`, `-Zexternal-clangrt` and others) to any rustc, and dropping
    `profiler_builtins` from what `build/rust/std/BUILD.gn` copies out of the sysroot, since the
    tree's standard library has no profiler runtime. Chromium proper uses many more crates and
    may need newer nightly features than 1.99 has; that is untested.
- **C++ library: the SDK's libc++** (`use_custom_libcxx = false`). Chromium's own libc++ would
  give the process two C++ libraries once Chromium calls the OS's C++ libraries (libbase-cpp
  and Cap'n Proto clients, see [libraries](../../library/README.md)). Patch Chromium where it
  depends on its own libc++ revision. The host tools keep Chromium's libc++, which clang 23
  built without complaint in the `d8` checks; building against the SDK's has not been tried.
- **GN toolchain:** add a `desktopos` toolchain definition over the [SDK](../../library/sdk.md)
  sysroot, in Chromium's `build/` repository, which V8 shares, so `d8` and Chromium use one
  definition. Audit platform detection, ABI flags, atomics, unwinding, symbol visibility and
  generated configuration. Setting `target_os` alone is not sufficient; `clang_lib` in
  `build/config/clang/BUILD.gn`, for one, asserts on an operating system it does not know.
- **Installation: a bundle on the [user volume](../../services/storage.md#what-the-user-volume-adds)**,
  built and staged by the ports repository (`../DesktopOS-Ports`) like its other ports, so the
  system volume's 256 MB slots (`DEFAULT_SLOT_SIZE` in [mkdiskimage.py](../../tools/mkdiskimage.py))
  do not limit it. The data volume a QEMU run uses is 64 MiB (`DEFAULT_SIZE` in
  [mkdesktopfs.py](../../tools/mkdesktopfs.py)) and `--update` keeps its size, which holds `d8`
  but not Chromium.
- **First target: `d8`**, as [below](#intermediate-ports). It proves the GN toolchain, the
  compilers and V8's platform layer on a checkout and build small enough for this Mac.
- **Platform model: Fuchsia's.** The native backends follow
  [Fuchsia's](#fuchsia-as-the-template) on a `desktopos` target that is otherwise POSIX
  (`is_posix`, `V8_OS_POSIX`). V8's memory, shared memory and sampler are the first.

## Blockers

What stands between the current tree and running Chromium's multi-process architecture, as
checked on 2026-10-21. None of them stands in the way of building `d8`.

### 1. No asynchronous signals

The kernel raises no signals. `SIGINT`, `SIGTERM`, `SIGHUP`, `SIGWINCH`, `SIGALRM` and `SIGCHLD`
are events on a process's [attention object](../../kernel/attention.md), whose handlers run at
blocking calls or on a thread of the C library's. `kill` reaches only the calling process and the
children it started, and is `EPERM` for any other. `ITIMER_REAL` posts `SIGALRM`; the
processor-time timers fail with `ENOSYS`, and `pthread_kill` fails because thread-directed signals
are not implemented ([sysdeps.cpp](../../library/base/mlibc/sysdeps.cpp)). Hardware faults do reach
`sigaction` handlers, through [exceptions](../../kernel/exceptions.md), which is what V8's
WebAssembly trap handler needs.

A port that follows Fuchsia does not need the rest: child exit comes from waiting on the process
handle, sampling profilers suspend threads and read their registers, and crashes go to exception
channels. A Linux path left in place that expects `SIGPROF` or another signal nothing sends gets
an error, or a warning in the log when it installs the handler.

### 2. C library gaps

The calls a native port reaches beyond what the rest of the system uses are implemented: stack
bounds through `pthread_getattr_np`, `fdatasync`, `getrlimit` and `setrlimit`, and thread names
(see [the C library](../../library/README.md#the-c-library)). Three differ from Linux in ways the
port has to allow for:

- The first thread's stack is fixed at 1 MiB unless the executable asks for more with
  `-z stack-size`, where Linux grows it to `RLIMIT_STACK`, usually 8 MiB. The browser and
  renderer executables should ask for what their main threads need.
- Only `RLIMIT_NOFILE` is enforced, with a ceiling of 4096. Lowering any other limit fails with
  `EINVAL`, so Linux sandbox code that lowers `RLIMIT_AS` or `RLIMIT_DATA` fails rather than
  running unconfined.
- A thread name is up to 63 bytes, where Linux keeps 15; a longer one fails with `ERANGE`.
- `mprotect` reaches only memory in the C library's own reservation. A program cannot change the
  protection of its own image, which the Loader placed in a reservation whose handle it keeps, so
  V8 cannot make its flags read-only after initialization, and the `d8` port defaults
  `--freeze-flags-after-init` off, as V8 does on AIX's component builds.

Missing, and needed only if Linux paths are reused: fork and exec, eventfd, timerfd,
signalfd, inotify (the native equivalent is
[directory watching](../../services/files.md)), POSIX timers, CPU affinity, `sched_getcpu`,
hard links, `msync` and pseudo-terminals.

### 3. Debugging

[lldb-server](../lldb/README.md) debugs a program it starts, from lldb on another machine:
breakpoints, stepping, registers, memory and the loaded libraries. What a browser-sized program
also wants is missing: attaching to a running process, so a renderer the browser started cannot
be debugged, and watchpoints, since hardware breakpoints and thread start and exit notices are not
implemented ([limitations](../../kernel/exceptions.md#limitations)).

### 4. Memory for the machine

QEMU runs get 1,024 MB by default (`qemu_memory` in [meson.options](../../meson.options)); a
browser, a renderer and a GPU process will want more. `tools/run.py --memory` already gives one
run a different amount.

## Existing foundations and OS work

These are gaps against the proposed target, not a claim that every corresponding Linux API must
be implemented. Native backends can often supply the required behavior without reproducing
Linux's implementation.

| Area | Current foundation | Work to close the gap |
|---|---|---|
| Toolchain and ABI | Cross-built ELF programs on aarch64 and x86_64; mlibc, libc++, compiler-rt and shared libraries. Clang and Rust have `desktopos` targets ([toolchain](../../toolchain/README.md)), and the [SDK](../../library/sdk.md) is laid out as their sysroot. [Library architecture](../../library/README.md). | The GN toolchain and C++ library decision under [decisions](#decisions-before-the-first-build). Reconcile Chromium's compiler and runtime requirements with the OS runtime. |
| Virtual memory and JIT | Demand paging, reservations, shared pagesets, copy-on-write and protection changes exist, and so do what V8 and PartitionAlloc ask of reservations: memory reserved inaccessible and opened later, discard, atomic replacement, aligned placement, costs that follow mapped memory rather than range size, and a low 4 GB nothing can map ([large reservations](../../kernel/memory/large-reservations-proposal.md)). [VM sysdeps](../../library/base/mlibc/sysdeps.cpp), [memory contracts](../../kernel/memory/memory.md). | Adapt V8 and PartitionAlloc to reserve through `vmarReserve`, and close the remaining gaps in the [large reservations proposal](../../kernel/memory/large-reservations-proposal.md). User-mode instruction-cache maintenance on aarch64 is already allowed. WebAssembly trap handling can use V8's POSIX trap handler through `sigaction`, and sampling profilers can suspend threads and read their registers; see [exceptions](../../kernel/exceptions.md). Measure the cost of a handled fault before relying on fault-driven designs. Executable memory needs the manifest's `jit` ([executable memory](../../library/loader.md#executable-memory)). |
| Processes | The Loader launches ELF images with arguments, environment, standard streams and up to 32 further handles of the launcher's ([handles at launch](../../library/loader.md#handles-at-launch)), returning a process handle that can wait for and end the process (every right, with the process started suspended, for a debugging launch), and supervises each one's unhandled exceptions. A [restricted launch](../../library/loader.md#restricted-launch) gives a child less than its manifest. The working directory travels in `PWD`. [Launch protocol](../../services/loader/loader.capnp). | Child launch policies per process type and reliable asynchronous exit and cancellation handling. Adapt Chromium's child launch to this model, as Fuchsia's does. A Linux-style fork/exec or zygote is an alternative, not a prerequisite for a native backend. |
| Threads and asynchronous I/O | Native threads, TLS, futexes, timers, waitable objects, event pairs and ports. libc poll/select wait on descriptor readiness events ([readiness](../../services/files.md#readiness-and-poll)), and epoll keeps them bound in a [watch set](../../services/files.md#watch-sets). [Sysdeps](../../library/base/mlibc/sysdeps.cpp), [Executor](../../library/executor.md). | Nonblocking behavior, wakeups, shutdown and cancellation. Integrate Chromium's message pumps with ports. Close the [C library gaps](#2-c-library-gaps), or adapt the callers. Existing descriptor serialization and RPC ownership need to support worker-pool use without serializing unrelated blocking I/O. |
| IPC and shared memory | Channels transfer bytes and typed handles; pagesets support shared mappings. [Channel contract](../../common-include/base/system/channel.h). `AF_UNIX` sockets and `socketpair` are channels underneath, and `SCM_RIGHTS` passes local sockets and handle descriptors ([local sockets](../../services/local-sockets.md)). | Implement Mojo's platform transport, process bootstrap, shared-buffer operations and handle ownership. Handle queue pressure, message sizing, rights reduction and peer death. Keep Chromium's Mojo interfaces; Cap'n Proto remains the OS service protocol. Mojo's POSIX channel over local sockets is an alternative compatibility route, but it also passes shared-memory and other descriptors, which would have to become handle descriptors. [Mojo architecture](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.47/mojo/README.md). |
| Files and profiles | Writable desktopfs, cached mappings, shared/private mmap and explicit flushes; files removed while open, byte-range locks, atomic rename between directories and directory watching. [File contracts](../../services/files.md), [durability](../../services/storage.md). | Add the metadata and path operations Chromium requires. Validate database journals, WAL/shared-memory coordination, sync ordering and crash recovery before persistent profiles. |
| Runtime loading | ELF dependency graphs, eager relocations, TLS and constructors support startup and runtime loading. [Loader](../../library/loader.md). | Prefer a static browser build at first. A component build loads hundreds of shared libraries; validate it against the Loader contract, including late initial-exec TLS. |
| Networking | TCP and UDP [sockets](../../services/network.md#sockets) over IPv4 and IPv6 through the lwIP-based network service, a [resolver](../../services/network.md#name-resolution) for address lookups, and TLS through [OpenSSL](../openssl/README.md), on virtio, the laptop's Ethernet and Intel Wi-Fi. [Networking](../../services/network.md), [drivers](../../drivers/README.md). | Validate against Chromium's use of nonblocking readiness, loopback, configuration and routing changes, connection lifecycle, IPv6, and TLS trust policy. Later cover proxies, network changes and network policy finer than [reach](../../services/network.md#reach). |
| Windows, input and software graphics | The Compositor accepts shared CPU-rendered and [GPU-drawn](../../services/windows.md#buffers-drawn-on-a-gpu) buffers, translucent windows, damage, configuration and input, with popups, cursors and a [clipboard](../../services/windows.md#clipboard) holding several MIME formats; one output. [Window contracts](../../services/windows.md). | Implement Ozone window, screen, surface and input backends. Map Viz software output into compositor buffers with correct stride, format, resize and release behavior. Extend window state and control, child windows, focus and text input: dead keys and input methods are [not implemented](../../services/windows.md#keyboard-text). Add drag and drop. Stage multi-display support. |
| Fonts and internationalization | Skia's text stack over FreeType, HarfBuzz and ICU, with installed-font discovery and fallback. [Text](../../library/text.md). | Provide Chromium's font manager with family/style discovery and fallback over the installed fonts, and install suitable font and locale/timezone data. Add keyboard layout and composed-text support. The existing font drawing API does not need to become Chromium's text renderer. |
| Security and authority | Kernel handle rights can be reduced on duplication; drivers receive selected grants. A program reaches only the services its manifest declares ([declared use](../../library/loader.md#declared-use)), and makes executable memory only with `jit`. A [restricted launch](../../library/loader.md#restricted-launch) gives one process less, the baseline included, from its first instruction, and bounds whatever that process launches, which the suite checks through the Loader. VFS supplies a common root. [Handle rights](../../kernel/syscall/handle.cpp), [VFS](../../services/files.md). | Write the renderer, GPU and utility-process policies as restrictions. Add restricted filesystem access, since a restriction can only keep or drop `vfs` as a whole, and brokers for allowed operations. Audit shared-memory permissions, executable mappings and resource abuse. Test that a compromised renderer cannot reacquire broad authority through the registry or device services, or through a service that opens others for it. |
| Desktop and devices | Native [application menus](../../services/windows.md#window-menus), [file dialogs](../../library/ui/files.md#dialogs), application bundles with launcher entries, and an [audio service](../../services/audio.md) for playback over HD audio. [Services](../../services), [drivers](../../drivers/README.md). | Map Chromium's select-file dialogs onto the native ones; add notifications, URL and file launching, secret storage, accessibility and power/session reporting. Audio needs a Chromium backend over the audio service; capture needs recording, input devices and permission controls. Crash reporting has capture ([exceptions](../../kernel/exceptions.md)); dumps and symbolization are still needed. Printing and device APIs can follow. |

Several details deserve early design work:

- **Address-space allocation:** a renderer reserves about 1.4 TB, most of it the V8 sandbox,
  which does not fit libc's 1 TB reservation, so V8 and PartitionAlloc reserve their own. The
  reservation sizes, the memory-manager changes made for them and those still proposed are in
  the [large reservations proposal](../../kernel/memory/large-reservations-proposal.md). See the
  [V8 sandbox design](https://v8.dev/blog/sandbox).
- **Readiness is a common OS contract:** improve it once for libc and Chromium. `poll` binds
  every descriptor again on each call; epoll's [watch sets](../../services/files.md#watch-sets)
  keep them bound. Declared or linkable APIs do not establish compatibility. See
  [readiness](../../services/files.md#readiness-and-poll).
- **Entropy is more than an API:** `getentropy` and `AT_RANDOM` come from the kernel's
  generator ([random.md](../../kernel/random.md)), but address placement is not randomized.
  Audit it alongside the runtime crypto interface.
- **Database correctness comes before profiles:** filesystem checkpointing is useful, but does
  not supply all application-level locking and lifetime rules. The system's
  [SQLite](../sqlite/README.md) runs over
  [byte-range locks](../../services/files.md#byte-range-locks) and a length every descriptor
  shares; Chromium's storage needs those and SQLite's
  [locking and recovery requirements](https://sqlite.org/lockingv3.html).

## Third-party port inventory

The authoritative manifest is the pinned Chromium revision's
[DEPS](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.47/DEPS). The following is a work
inventory, not an exhaustive package list or a promise that every listed library is enabled in
every release.

| Component | Porting work and staging |
|---|---|
| Chromium base, content, Blink, Mojo and Viz | The main platform port: build flags, OS utilities, processes, scheduling, storage, IPC, rendering and sandbox backends, modeled on [Fuchsia's](#fuchsia-as-the-template). Blink remains the web engine; it is not replaced by the OS UI library. |
| V8 and Chromium allocators | Native platform support, JIT/Wasm, memory reservation/protection, worker threads, clocks, entropy and snapshots. Audit PartitionAlloc as well as V8; the presence of mimalloc in the OS does not satisfy Chromium's allocator contracts. [V8 POSIX platform implementation](https://github.com/v8/v8/blob/392e44423f46d75904da712fadea4c7d5d97967f/src/base/platform/platform-posix.cc). |
| Skia, FreeType, HarfBuzz and ICU | Ports of [Skia](../skia/README.md) (raster and Graphite over Vulkan), FreeType, [HarfBuzz](../harfbuzz/README.md) and [ICU](../icu/README.md) exist, pinned to Chromium m149's revisions for the native UI. Chromium builds its pinned copies; adapt font discovery and data packaging. Fontconfig is an optional reuse choice versus a native font manager. |
| Network and crypto dependencies | BoringSSL and selected resolver, protocol and compression dependencies such as nghttp2, zlib and Brotli, in the pinned build graph. The system's OpenSSL serves Python, OpenSSH and curl ([network](../../services/network.md)) and is not interchangeable with Chromium's BoringSSL. |
| TCP/IP stack and certificate data | The OS stack is lwIP behind the [network service](../../services/network.md), separate from the browser's networking libraries. Validate its socket semantics, IPv6 and throughput against Chromium's needs. Plan trust-store distribution and updates; a crypto library alone supplies neither IP networking nor trust policy. |
| SQLite, LevelDB and content libraries | Build browser storage and the selected image/compression libraries, for example PNG, JPEG, WebP and AVIF support. The system's SQLite, libpng, libjpeg-turbo and zlib ports show what these need, but Chromium pins its own copies. These generally have smaller OS interfaces, but still need threading, SIMD/toolchain configuration, file semantics and resource packaging validated. |
| ANGLE, Dawn and a graphics implementation | Later acceleration work: ANGLE for GL translation and Dawn for WebGPU, over the Vulkan the [Mesa port](../mesa/README.md) supplies (RADV on the AMD GPU, Venus under virtio-gpu), with windows presented through `VK_DESKTOP_window_surface`. Chromium's GPU-process buffer sharing, synchronization and isolation are additional OS work. SwiftShader is a possible software implementation, with its own port and performance cost. |
| FFmpeg, WebRTC and selected codecs | Add playback and real-time communication with Chromium audio/capture backends. Codecs alone do not supply sound devices, microphones, cameras or accelerated decoding. PDFium, printing and spellchecking can be staged by feature selection. Track third-party distribution requirements with the chosen feature set. |
| Crashpad and diagnostics | Provide a native crash capture backend or a scoped local reporting alternative, plus symbols, stacks and logs. Crashpad's Fuchsia backend is the closest model for the [exception channels and crash handlers](../../kernel/exceptions.md). |
| Linux desktop libraries, if reusing their backends | GTK/GLib, D-Bus, X11 or Wayland, libxkbcommon, NSS integration, ALSA/PulseAudio and CUPS are conditional work, not a mandatory native-port checklist. Each retained Linux backend brings its own OS assumptions. Replace or disable the selected paths explicitly. |

## Intermediate ports

Smaller programs that share Chromium's build system, runtime or OS needs, and find gaps before
a browser-sized build does. In proposed order:

1. **V8's `d8` shell.** V8 builds on its own with GN, so this proves the GN toolchain against the
   SDK at a fraction of Chromium's size. It exercises a native V8 platform modeled on
   `platform-fuchsia.cc`, JIT through `jit`, the sandbox reservation through `vmarReserve`,
   WebAssembly bounds traps through `sigaction`, main-thread stack bounds and ICU. V8's mjsunit
   and test262 suites are thorough runtime tests.
2. **Node.js.** libuv's event loop on epoll watch sets, file watching, DNS, TCP and TLS over the
   existing OpenSSL. Child processes with extra stdio descriptors get them through
   `posix_spawn` only if each is a local socket or a handle descriptor
   ([the C library](../../library/README.md#the-c-library)); libuv's pipes are socket pairs.
   Electron needs Node, and its test suite is large.
3. **Crashpad**, standalone, with its Fuchsia backend as the template: minidumps for every later
   crash, and exception handling from another process.
4. **LevelDB, and SQLite's WAL and locking tests:** the file semantics browser profiles depend
   on (byte-range locks, `fdatasync`, atomic rename, mapped files), in small programs.
5. **Dawn or ANGLE**, standalone, running their end-to-end tests over RADV and Venus. This checks
   Mesa before Chromium's GPU process depends on it, and belongs with the acceleration work.

Within Chromium, the targets then stage the port: `base_unittests`, `mojo_unittests` (whose
multi-process tests give children handles at launch), `content_shell --single-process` over Ozone's
headless platform (`--ozone-platform=headless`) or `headless_shell`, which render pages before
the launch and sandbox work is done, then multiple processes, then the native Ozone backend.

## Proposed milestones

Each milestone should produce a runnable artifact and smaller tested OS changes. Networking and
desktop services can proceed independently once their common I/O and authority contracts are
defined; they need not wait for the complete renderer.

| Milestone | Exit evidence |
|---|---|
| 1. Settle the build | With the [decisions](#decisions-before-the-first-build) made and the release pinned: generate its dependency and feature inventory, add the `desktopos` GN toolchain, and cross-build `d8` against the OS SDK. Record required runtime and compiler adjustments and disabled features. The toolchain and `d8` are done for x86_64; the inventory is not. |
| 2. Prove runtime primitives | Run V8's JavaScript, JIT and Wasm tests. Close the [C library gaps](#2-c-library-gaps). Exercise memory protection, aligned reservations, threads, timer wakeups, nonblocking streams, child exit and IPC transfer under failure. |
| 3. Run Chromium's base and Mojo | `base_unittests` and `mojo_unittests`, with handles passed at launch. |
| 4. Run Chromium content | Build `content_shell`, first single-process and headless, then multi-process through native Ozone. Render a local page with working input, resize and multiple processes. Demonstrate shared-buffer release and child-crash cleanup. |
| 5. A usable browser | Add HTTPS and persistent storage, complete renderer confinement, and supply window and desktop integration. Prove profile restart and recovery, and denied access from a compromised-child test. Any earlier network tests run as development fixtures; an unrestricted build is not the distributable result. |
| 6. Expand and maintain | Media, acceleration, accessibility and other integrations, x86_64, [Electron](#electron-on-top), release packaging, updates, regression tests and repeatable upstream rebases. |

OS changes use `tools/run.py test aarch64 --headless` and the x86_64 equivalent, with both
default and `--hardware` device sets. Add focused upstream tests and end-to-end browser fixtures
as each port becomes runnable. Rendering needs pixel and interactive checks beyond a successful
boot. Measure cold startup, resident memory, idle CPU, input/frame latency, IPC load and failure
cleanup; do not infer browser performance from the current terminal workload. See
[tracing](../../library/trace.md).

## Electron on top

Electron combines Node in its main process with Chromium's renderer and helper processes. A Node
port alone does not provide Electron, and a Chromium window alone does not provide its
main-process APIs. See Electron's
[process model](https://www.electronjs.org/docs/latest/tutorial/process-model).

Electron pins its own Chromium and Node revisions and patches both
([DEPS](https://github.com/electron/electron/blob/main/DEPS)); choosing Electron later means
moving the Chromium port to its pin. Beyond the Chromium port it needs:

- **libuv and Node.js:** libuv's event loop, streams, filesystem operations and watchers,
  process control, TTY and library loading, then Node's OS-specific code, and Electron's
  integration of the Node and Chromium event loops. Stage timers, files and workers before full
  network and child-process coverage. Electron builds Node against Chromium's BoringSSL;
  standalone Node normally brings OpenSSL. See the
  [libuv design](https://docs.libuv.org/en/v1.x/design.html) and
  [Electron build arguments](https://github.com/electron/electron/blob/main/build/args/all.gn).
- **Main-process APIs:** BrowserWindow, preload and `contextBridge`, IPC between main and
  renderer, menus and dialogs mapped onto the native ones.
- **Isolation:** the V8 heap sandbox and Electron's context isolation do not replace an OS
  process sandbox. See [Electron sandboxing](https://www.electronjs.org/docs/latest/tutorial/sandbox).

Its first milestone is a packaged local application with BrowserWindow, preload/contextBridge,
main/renderer messages, Node file I/O and clean shutdown, recording every missing API and
temporary restriction.

Pure JavaScript applications using a supported API subset are the first candidates. An existing
application's package may also contain `.node` addons, terminal/pty code, platform checks, shell
commands, native executables or update/install tools. Each is part of that application's port.
Node-API can reduce version coupling but does not make Linux binaries work on another OS.
Electron-specific native modules must be built against the selected Electron headers and
configuration and the target ABI; see
[native modules](https://www.electronjs.org/docs/latest/tutorial/using-native-node-modules).
Addon loading needs validating against the [Loader](../../library/loader.md) contract, which may
need symbol versions, unloading or late initial-exec TLS.

Define a platform identifier, application/resource layout, writable profile/cache paths and a
launch manifest. Extend packaging tools or initially assemble bundles on the host; on-device npm
is not required to run a prepackaged app. Existing auto-updaters, keychains, single-instance
coordination, URL handlers and developer tools need explicit support decisions. DRM modules and
proprietary helpers may not be available for a new target, even after the open-source runtime
works.

## Ongoing cost

The largest uncertainties are upstream platform assumptions, memory/JIT behavior, secure process
bootstrap, asynchronous I/O semantics and graphics performance. A first window leaves substantial
compatibility work. Treat this as a sustained OS and upstream-port effort, with ownership for
dependency updates and security fixes, rather than assigning a calendar estimate before the early
build and runtime milestones expose the actual patch surface.
