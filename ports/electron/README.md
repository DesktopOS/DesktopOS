# Electron port: proposed scope and gaps

Status: high-level proposal. Upstream sources were reviewed on 2026-09-09; the
current-foundation column below was checked against the tree on 2026-10-16. No
Electron, Chromium or Node.js build has been attempted. Upstream links track moving branches; the first
implementation milestone must replace them with the selected release revisions.
The milestones below describe proposed work, not supported functionality.

Porting Electron means adding a browser-class application platform to DesktopOS.
The largest work is below Electron: Chromium's process, memory, IPC, networking
and graphics integration, plus the operating-system facilities these depend on.
An offline demonstration is a smaller target than a platform that can run existing
Electron applications reliably.

## Target and approach

Start with a source port for aarch64 in QEMU, followed by x86_64. Keep the shared
OS contracts portable and run their existing tests on both architectures. Existing
Linux Electron binaries, native modules and bundled helper executables would not
be compatible just because DesktopOS uses ELF and provides some POSIX APIs.

Use three levels of compatibility to keep scope explicit:

1. **Demonstration:** a packaged local HTML/CSS/JavaScript application in one
   software-rendered window, with a Node main process, a separate renderer and
   working Electron IPC. A trusted offline test can precede a finished sandbox.
2. **Useful application platform:** HTTPS, persistent profiles, clipboard and
   dialogs, multiple windows, reliable child processes, renderer isolation and
   an application installation format. Validate selected real applications.
3. **Broader compatibility:** native addons and helpers, acceleration, media,
   accessibility, desktop integrations and an ongoing security update process.
   Individual applications may need these earlier.

Electron combines Node in its main process with Chromium renderer and helper
processes. A Node port alone does not provide Electron, and a Chromium window
alone does not provide its main-process APIs.
See Electron's [process model](https://www.electronjs.org/docs/latest/tutorial/process-model).

| Strategy | Scope and tradeoff |
|---|---|
| Native DesktopOS target — proposed | Add OS backends in Chromium, V8, libuv and Electron; use native channels, pagesets and the Compositor. Extend reusable libc facilities where their semantics fit. Preserves the OS architecture but requires maintaining a new platform across several upstream projects. |
| Reuse the Linux source paths | Implement a much larger POSIX/Linux compatibility surface and port the selected Linux desktop libraries. This can reduce some upstream changes, but Linux-specific process, IPC, sandbox and device assumptions remain. Defining a Linux build flag does not supply those contracts. |
| Linux binary compatibility | Add the Linux syscall ABI, dynamic loader/library environment and desktop services expected by distributed binaries. This is a separate OS compatibility project, substantially beyond a source port. |

A native Ozone backend is a suitable window-system boundary. Ozone abstracts input,
windows, displays and rendering surfaces; it does not abstract all of Chromium's
OS dependencies. Wayland is an alternative if running other Wayland clients is
also a goal, but would add a server/protocol integration project.
See Chromium's [Ozone overview](https://chromium.googlesource.com/chromium/src/+/main/docs/ozone_overview.md).
The [native UI architecture](../../library/ui.md) describes the window, input,
rendering and desktop-service foundations the system's own framework uses.

## Existing foundations and OS work

These are gaps against the proposed target, not a claim that every corresponding
Linux API must be implemented. Native backends can often supply the required
behavior without reproducing Linux's implementation.

| Area | Current foundation | Work to close the gap |
|---|---|---|
| Toolchain and ABI | Cross-built ELF programs on aarch64 and x86_64; mlibc, libc++, compiler-rt and shared libraries. Clang has a `desktopos` target ([toolchain](../../toolchain/README.md)), and the [SDK](../../library/sdk.md) is laid out as its sysroot. [Library architecture](../../library/README.md). | Add a GN toolchain over the SDK. Audit platform detection, ABI flags, atomics, unwinding, symbol visibility and generated configuration. Reconcile Chromium's compiler/C++ runtime requirements with the OS runtime; avoid incompatible C++ runtimes across native API boundaries. Add a Rust target/runtime configuration if required by the selected Chromium dependency graph. |
| Virtual memory and JIT | Demand paging, reservations, shared pagesets, copy-on-write and protection changes exist, and so do what V8 and PartitionAlloc ask of reservations: memory reserved inaccessible and opened later, discard, atomic replacement, aligned placement, and costs that follow mapped memory rather than range size ([large reservations](../../kernel/memory/large-reservations-proposal.md)). [VM sysdeps](../../library/base/mlibc/sysdeps.cpp), [memory contracts](../../kernel/memory/memory.md). | Adapt V8 and Chromium allocation paths, and close the remaining gaps in the [large reservations proposal](../../kernel/memory/large-reservations-proposal.md), above all an inaccessible low 4 GB, which on x86-64 needs position-independent code. User-mode instruction-cache maintenance on aarch64 is already allowed. WebAssembly trap handling can use V8's POSIX trap handler through the C library's `sigaction`, and sampling profilers can suspend threads and read their registers; see [exceptions](../../kernel/exceptions.md). Measure the cost of a handled fault before relying on fault-driven designs. Audit address-space randomization. Executable memory needs the manifest's `jit` ([executable memory](../../library/loader.md#executable-memory)). |
| Processes | The Loader launches ELF images with arguments, environment and standard streams, returning a process handle that can wait for and end the process (every right, with the process started suspended, for a debugging launch), and supervises each one's unhandled exceptions. The working directory travels in `PWD`. [Launch protocol](../../services/loader/loader.capnp). | Add explicit inherited IPC/capability grants, child launch policies and reliable asynchronous exit/cancellation handling. Adapt Chromium child launch and libuv spawn to this model. A Linux-style fork/exec or zygote implementation is an alternative, not a prerequisite for a native backend. |
| Threads and asynchronous I/O | Native threads, TLS, futexes, timers, waitable objects, event pairs and ports. libc poll/select wait on descriptor readiness events ([readiness](../../services/files.md#readiness-and-poll)), and epoll keeps them bound in a [watch set](../../services/files.md#watch-sets). [Sysdeps](../../library/base/mlibc/sysdeps.cpp), [Executor](../../library/executor.md). | Nonblocking behavior, wakeups, shutdown and cancellation. Integrate Chromium message pumps and libuv loops with ports. Expand pthread/clock/signal behavior where required, or adapt the callers. Existing descriptor serialization and RPC ownership need to support worker-pool use without serializing unrelated blocking I/O. |
| IPC and shared memory | Channels transfer bytes and typed handles; pagesets support shared mappings. [Channel contract](../../common-include/base/system/channel.h). `AF_UNIX` sockets and `socketpair` are channels underneath, and `SCM_RIGHTS` passes local sockets and handle descriptors ([local sockets](../../services/local-sockets.md)). | Implement Mojo platform transport, process bootstrap, shared-buffer operations and handle ownership. Handle queue pressure, message sizing, rights reduction and peer death. Keep Chromium's Mojo interfaces; Cap'n Proto remains the OS service protocol. Mojo's POSIX channel over local sockets is an alternative compatibility route, but it also passes shared-memory and other descriptors, which would have to become handle descriptors. |
| Files and profiles | Writable desktopfs, cached mappings, shared/private mmap and explicit flushes; files removed while open, byte-range locks, atomic rename between directories and directory watching. [File contracts](../../services/files.md), [durability](../../services/storage.md). | Add the metadata and path operations Chromium requires. Validate database journals, WAL/shared-memory coordination, sync ordering and crash recovery before persistent profiles. |
| Runtime loading | ELF dependency graphs, eager relocations, TLS and constructors support startup and runtime loading. [Loader](../../library/loader.md). | Validate native addon loading against the Loader contract; extend it where addons require symbol versions, unloading or late initial-exec TLS. |
| Networking | TCP and UDP [sockets](../../services/network.md#sockets) over IPv4 and IPv6 through the lwIP-based network service, a [resolver](../../services/network.md#name-resolution) for address lookups, and TLS through [OpenSSL](../openssl/README.md), on virtio, the laptop's Ethernet and Intel Wi-Fi. [Networking](../../services/network.md), [drivers](../../drivers/README.md). | Validate against Chromium's use of nonblocking readiness, loopback, configuration and routing changes, connection lifecycle, IPv6, and TLS trust policy. Later cover proxies, network changes and application-specific protocols. |
| Windows, input and software graphics | The Compositor accepts shared CPU-rendered and [GPU-drawn](../../services/windows.md#buffers-drawn-on-a-gpu) buffers, translucent windows, damage, configuration and input, with popups, cursors and a [plain-text clipboard](../../services/windows.md#clipboard); one output. [Window contracts](../../services/windows.md). | Implement Ozone window/screen/surface/input backends. Map Skia/Viz software output into compositor buffers with correct stride, format, resize and release behavior. Extend window state/control, popup/child windows, cursors, focus and text input/IME; extend clipboard formats and add drag-and-drop protocols. Stage multi-display support according to application needs. |
| Fonts and internationalization | Skia's text stack over FreeType, HarfBuzz and ICU, with installed-font discovery and fallback. [Text](../../library/text.md). | Bring Chromium's shaping and Unicode stack, provide family/style discovery and fallback, and install suitable font and locale/timezone data. Add keyboard layout and composed-text support. The existing font drawing API does not need to become Chromium's text renderer. |
| Security and authority | Kernel handle rights can be reduced on duplication; drivers receive selected grants. A program reaches only the services its manifest declares ([declared use](../../library/loader.md#declared-use)), and makes executable memory only with `jit`; every process of one program gets the same set. VFS supplies a common root. [Handle rights](../../kernel/syscall/handle.cpp), [VFS](../../services/files.md). | Add per-process bootstrap policy narrower than the program's manifest, restricted filesystem access and brokers for allowed operations. Define renderer, GPU and utility-process authority separately. Audit shared-memory permissions, executable mappings and resource abuse. Test that a compromised renderer cannot reacquire broad authority through the Loader, registry or device services. |
| Desktop and devices | Native [application menus](../../services/windows.md#window-menus), [file dialogs](../../library/ui/files.md#dialogs), application bundles with launcher entries, and an [audio service](../../services/audio.md) for playback over HD audio. [Services](../../services), [drivers](../../drivers/README.md). | Map Electron's menus and dialogs onto the native ones; add notifications for applications, URL/file launching, secret storage, accessibility and power/session reporting. Audio needs a Chromium backend over the audio service; capture needs recording, input devices and permission controls. Crash reporting has capture: crash handlers, thread suspension, register and memory reads ([exceptions](../../kernel/exceptions.md)); dumps and symbolization are still needed. Printing and device APIs can follow selected applications. |

Several details deserve early design work:

- **Address-space allocation:** a renderer reserves about 1.4 TB, most of it the
  V8 sandbox, which does not fit libc's 1 TB reservation, so V8 and PartitionAlloc
  reserve their own. The reservation sizes, the memory-manager changes made for them
  and those still proposed are in the
  [large reservations proposal](../../kernel/memory/large-reservations-proposal.md).
  See the [V8 sandbox design](https://v8.dev/blog/sandbox).
- **Readiness is a common OS contract:** improve it once for libc, libuv and
  Chromium. `poll` binds every descriptor again on each call; epoll's
  [watch sets](../../services/files.md#watch-sets) keep them bound, and are what libuv's
  Linux backend would use. Declared or linkable APIs do not establish compatibility.
  See [readiness](../../services/files.md#readiness-and-poll).
- **Isolation belongs at process creation:** restricted children must begin with
  restricted authority. Declared use gives every process of a program what its
  manifest declares; a renderer needs less than its browser process. Add explicit
  grants to launch rather than relying on a child to discard access later. The V8 heap
  sandbox and Electron's context isolation do not replace an OS process sandbox.
  See [Chromium sandbox principles](https://chromium.googlesource.com/chromium/src/+/main/docs/design/sandbox.md)
  and [Electron sandboxing](https://www.electronjs.org/docs/latest/tutorial/sandbox).
- **Entropy is more than an API:** `getentropy` and `AT_RANDOM` come from the
  kernel's generator ([random.md](../../kernel/random.md)), but address placement
  is not randomized. Audit it alongside the runtime crypto interface.
- **Database correctness comes before profiles:** filesystem checkpointing is
  useful, but does not supply all application-level locking and lifetime rules.
  The system's [SQLite](../sqlite/README.md) runs over
  [byte-range locks](../../services/files.md#byte-range-locks) and a length every
  descriptor shares; Chromium's storage needs those and SQLite's
  [locking and recovery requirements](https://sqlite.org/lockingv3.html).

## Third-party port inventory

Choose an Electron release and pin its Chromium, Node and transitive dependencies
together. Electron maintains patches against these projects; independently
choosing current releases would add integration work. The authoritative manifests
are Electron's [DEPS](https://github.com/electron/electron/blob/main/DEPS) and the
corresponding Chromium revision's [DEPS](https://chromium.googlesource.com/chromium/src/+/main/DEPS).
The following is a work inventory, not an exhaustive package list or a promise
that every listed library is enabled in every release.

| Component | Porting work and staging |
|---|---|
| Chromium base, content, Blink, Mojo and Viz | The main platform port: build flags, OS utilities, processes, scheduling, storage, IPC, rendering and sandbox backends. Blink remains the web engine; it is not replaced by the OS UI library. Mojo already abstracts messages, data pipes and shared buffers, but needs a native transport. [Mojo architecture](https://chromium.googlesource.com/chromium/src/+/main/mojo/README.md). |
| V8 and Chromium allocators | Native platform support, JIT/Wasm, memory reservation/protection, worker threads, clocks, entropy and snapshots. Audit PartitionAlloc as well as V8; the presence of mimalloc in the OS does not satisfy Chromium's allocator contracts. [V8 POSIX platform implementation](https://github.com/v8/v8/blob/main/src/base/platform/platform-posix.cc). |
| libuv and Node.js | Port libuv's event loop, streams, filesystem operations/watchers, process control, TTY and library loading, then Node's OS-specific code. Stage timers/files/workers before full network and child-process coverage. Electron also needs its Node/Chromium event-loop integration. [libuv design](https://docs.libuv.org/en/v1.x/design.html). |
| Skia, FreeType, HarfBuzz and ICU | Ports of [Skia](../skia/README.md) (raster and Graphite over Vulkan), FreeType, [HarfBuzz](../harfbuzz/README.md) and [ICU](../icu/README.md) exist, pinned to Chromium m149's revisions for the native UI. Build Chromium's pinned rendering/text stack; adapt font discovery and data packaging. Reuse ports where versions/configurations permit. Fontconfig is an optional reuse choice versus a native font manager. |
| Network and crypto dependencies | Port BoringSSL and selected resolver/protocol/compression dependencies such as c-ares, llhttp, nghttp2, zlib and Brotli. Use the pinned build graph to settle the exact set. Electron currently builds Node against Chromium's BoringSSL; standalone Node normally brings its own OpenSSL dependency, so these should not be planned as interchangeable builds. [Electron build arguments](https://github.com/electron/electron/blob/main/build/args/all.gn), [Node dependencies](https://github.com/nodejs/node/blob/main/doc/contributing/maintaining/maintaining-dependencies.md). |
| TCP/IP stack and certificate data | The OS stack is lwIP behind the [network service](../../services/network.md), separate from the browser's networking libraries. Validate its socket semantics, IPv6 and throughput against Chromium's needs. Plan trust-store distribution/updates and any platform certificate integration selected by Chromium; a crypto library alone supplies neither IP networking nor trust policy. |
| SQLite, LevelDB and content libraries | Build browser storage and the selected image/compression libraries, for example PNG, JPEG, WebP and AVIF support. The system's SQLite, libpng, libjpeg-turbo and zlib ports show what these need, but Chromium pins its own copies. These generally have smaller OS interfaces, but still need threading, SIMD/toolchain configuration, file semantics and resource packaging validated. |
| ANGLE, Dawn and a graphics implementation | Later acceleration work: ANGLE for GL translation and Dawn for WebGPU, over the Vulkan the [Mesa port](../mesa/README.md) supplies (RADV on the AMD GPU, Venus under virtio-gpu), with windows presented through `VK_DESKTOP_window_surface`. Chromium's GPU-process buffer sharing, synchronization and isolation are additional OS work. SwiftShader is a possible software API implementation, with its own port and performance cost. |
| FFmpeg, WebRTC and selected codecs | Add playback and real-time communication with Chromium audio/capture backends. Codecs alone do not supply sound devices, microphones, cameras or accelerated decoding. PDFium, printing and spellchecking can be staged by feature selection. Track third-party distribution requirements with the chosen feature set. |
| Crashpad and diagnostics | Provide a native crash capture backend or a scoped local reporting alternative, plus symbols, stacks and logs. Crashpad's Fuchsia backend is the closest model for the [exception channels and crash handlers](../../kernel/exceptions.md). Keep host-side debugging usable from the first executable onward; complete crashReporter compatibility can follow. |
| Linux desktop libraries, if reusing their backends | GTK/GLib, D-Bus, X11 or Wayland, libxkbcommon, NSS integration, ALSA/PulseAudio and CUPS are conditional work, not a mandatory native-port checklist. Each retained Linux backend brings its own OS assumptions. Replace or disable the selected paths explicitly. [Electron build selection](https://github.com/electron/electron/blob/main/BUILD.gn). |

Keep GN, Ninja, depot_tools, Python, Node/npm and resource/snapshot generators on a
supported development host initially. Export DesktopOS libraries and headers into
a sysroot; let the Electron build own its dependency graph and let the OS build
package the resulting binaries/data. Self-hosting the browser toolchain is a
separate goal. Cross-OS target support and host-generated snapshots need work;
setting `target_os` is not sufficient. See the
[Electron build instructions](https://www.electronjs.org/docs/latest/development/build-instructions-gn).

## Proposed milestones

Each milestone should produce a runnable artifact and smaller tested OS changes.
Networking and desktop services can proceed independently once their common I/O
and authority contracts are defined; they need not wait for the complete renderer.

| Milestone | Exit evidence |
|---|---|
| 1. Select scope and prove the toolchain | Pin an Electron release, choose one representative application, generate its actual dependency/feature inventory, and cross-build a small GN target against the OS SDK. Record required runtime/compiler adjustments and disabled features. |
| 2. Prove runtime primitives | Run V8 JavaScript, JIT/Wasm tests and a focused libuv harness. Exercise memory protection, aligned reservations, threads, timer wakeups, nonblocking streams, child exit and IPC transfer under failure. A reduced Node executable can follow without claiming complete Node support. |
| 3. Run Chromium content | Build `content_shell`, first with headless/software output, then through native Ozone. Render a local page with working input, resize and multiple processes. Demonstrate shared-buffer release and child-crash cleanup. |
| 4. Run the Electron demonstration | Open a local packaged app with BrowserWindow, preload/contextBridge, main/renderer messages, Node file I/O and clean shutdown. Record every missing API and temporary restriction. |
| 5. Support a useful selected application | Add HTTPS and persistent storage, complete renderer confinement, and supply the selected app's window/desktop APIs. Prove profile restart/recovery and denied access from a compromised-child test. Any earlier network tests run as development fixtures; an unrestricted build is not the distributable result. |
| 6. Expand and maintain compatibility | Port required addons/helpers, add media/acceleration and other integrations, support x86_64, and establish release packaging, updates, regression tests and repeatable upstream rebases. |

OS changes use `tools/run.py test aarch64 --headless` and the x86_64 equivalent,
with both default and `--hardware` device sets. Add focused upstream tests and
end-to-end browser fixtures as each port becomes runnable. Rendering needs pixel
and interactive checks beyond a successful boot. Measure cold startup, resident
memory, idle CPU, input/frame latency, IPC load and failure cleanup; do not infer
browser performance from the current terminal workload. See [tracing](../../library/trace.md).

## Application compatibility and ongoing cost

Pure JavaScript applications using a supported API subset are the first candidates.
An existing application's package may also contain `.node` addons, terminal/pty
code, platform checks, shell commands, native executables or update/install tools.
Each is part of that application's port. Node-API can reduce version coupling but
does not make Linux binaries work on another OS. Electron-specific native modules
must be built against the selected Electron headers/configuration and target ABI.
See [native modules](https://www.electronjs.org/docs/latest/tutorial/using-native-node-modules).

Define a platform identifier, application/resource layout, writable profile/cache
paths and a launch manifest. Extend packaging tools or initially assemble bundles
on the host; on-device npm is not required to run a prepackaged app. Existing
auto-updaters, keychains, single-instance coordination, URL handlers and developer
tools need explicit support decisions. DRM modules and proprietary helpers may
not be available for a new target, even after the open-source runtime works.

The largest uncertainties are upstream platform assumptions, memory/JIT behavior,
secure process bootstrap, asynchronous I/O semantics and graphics performance.
A first window leaves substantial compatibility work. Treat this as a sustained
OS and upstream-port effort, with ownership for dependency updates and security
fixes, rather than assigning a calendar estimate before the early build/runtime
milestones expose the actual patch surface.

The first detailed follow-ups should cover the SDK/build target, VM/JIT contract,
event-driven I/O, restricted process launch/Mojo transport, networking, profile
filesystem semantics and the Ozone software backend. These close reusable OS gaps
and provide independent evidence for deciding how far to take Electron support.
