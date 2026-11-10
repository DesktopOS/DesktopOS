# DesktopOS

DesktopOS is a desktop operating system written from the ground up: its own kernel, drivers,
file system, window system and UI framework, with a POSIX-flavored user space on top so that
programs like zsh, Python, OpenSSH and curl run on it. It boots on 64-bit PCs and ARM machines,
in QEMU and on real hardware.

It is a personal project and a working system, not a product. Nothing about it is stable: the
whole system is built from this repository, so any interface can change in a single commit.

> [!WARNING]
> DesktopOS is an experiment. Do not use it in production, trust it with data you cannot afford
> to lose, or rely on it for anything that matters. Its file system is young, on-disk formats
> change without migration, and its security model is only partly built (see [Security](#security)). Keep
> backups of anything you put on it, and of any disk you install it beside another system on.

<!-- A screenshot of the desktop belongs here. -->

## Background

Operating systems have been a lifelong interest and passion of mine, and DesktopOS has been my
outlet for playing with ideas and concepts in them over the years. The idea is older than any of
the code: as a child I wrote an "operating system" in QuickBasic. Nothing from that era carries
over, of course, but it planted the seed.

This version began in 2003 as a boot sector and a floppy disk image. The history goes back that
far: the oldest commits are imported from backups made before the project used version control,
and git takes over in 2008.

There have been long stretches when nothing happened at all, as other hobbies, work and family
came first. AI-assisted development has brought my interest back, and with it I have taken the
system far beyond anything I ever imagined having the time to build. Most of the system as it
stands was written in 2026.

## Philosophy

- **One system, one repository.** The kernel, drivers, services, libraries, applications, ports
  of outside software and the compiler that builds them all live here and move together. There are
  no external users to stay compatible with, so the best design wins over the existing one, even
  when it breaks everything that uses it.
- **Small kernel, everything else a program.** The kernel provides threads, address spaces,
  memory, interrupts and a handful of kernel objects reached through handles with rights.
  Drivers, file systems, networking, the compositor and the rest run as user-space services that
  talk over Cap'n Proto RPC on kernel channels. A program can open only the services its
  manifest declares that it uses, and never more than whatever started it could (see
  [Security](#security)).
- **Familiar from above, its own design underneath.** Programs get a C library (mlibc), libc++
  and enough POSIX to port real software, but the system underneath is not Unix: there is no
  `fork` or `exec`, programs start through the Loader with `posix_spawn`, and paths, devices and
  settings are organized the system's own way.
- **One person's computer, for a power user.** DesktopOS is designed for a single user at a
  keyboard and mouse, not for several people sharing a machine or for touch. That keeps the
  system simpler, and frees it to favor speed and control over hand-holding: the window manager
  arranges windows in workspaces and stacks, and a launcher is a keystroke away.
- **Consistent and polished.** Power-user does not mean rough. The applications the system
  ships are built from one UI framework and one visual style, so controls look and behave the
  same everywhere, down to their margins. The look borrows from late-1990s and early-2000s
  desktops, redrawn as vectors so it scales to any display density.
- **A sealed system, a separate user.** The system is one read-only image, identified by a digest
  of its contents (its seal), so the system that boots is exactly the one that was built.
  Everything that belongs to the person lives apart from it on a user volume: home directory,
  settings, fonts and installed applications. Replacing the system never touches the user volume,
  and an installed PC pulls a newer image from a web server in seconds. The same image runs from a
  USB stick, an internal SSD or a network boot, and the user volume can be on a USB stick or an
  SSD partition whichever way the system arrived.
- **Measured, tested and documented.** A test suite runs inside the OS, on both architectures,
  with virtual and emulated real devices. Tracing shows where time goes. Design decisions and how
  each part works are written down in Markdown beside the code they describe.

## How the design differs

Starting from nothing let DesktopOS build in properties that mainstream systems retrofit or lack:

- **The application is the principal.** Authority comes from handles and manifests, not a user
  ID. A program has what started it, narrowed by its manifest, so an exploited `curl` reaches the
  network and nothing else, while zsh and a program built in `~/bin`, having no manifest, pass on
  their launcher's authority without prompting. The Loader builds each process from nothing
  rather than forking one, so a child holds only what it was given.
- **Services know who is calling.** A service acting for its callers, such as the Logger or the
  compositor, takes the caller's identity from the connection the Loader named, never from a
  message, so a program cannot log as another or borrow authority by claiming to be someone else.
- **Confinement keeps paths meaningful.** A sandboxed program sees subtrees of the one namespace
  at their real paths; what it may not see is missing rather than remapped, so a path means the
  same thing in every process and every log. A terminal profile or the `sandbox` command confines a
  coding agent's files, services and network reach in one step.
- **Files are memory.** A file is a pageset that a user-space file system fills on demand, so file
  systems outside the kernel share its one page cache. Pipes, window buffers, shared memory and
  device buffers are the same kind of object.
- **Address space has rights too.** Reservations are handles with rights, so a region can be
  made that never holds executable code, and only a program whose manifest declares `jit` can make
  writable memory executable.
- **Memory is charged to whoever causes it.** The kernel objects a program creates, such as queued
  messages and handles, count against its own limit, and each window's buffers are charged to the
  program drawing it rather than the compositor, so the out-of-memory killer counts them where
  they belong.
- **Waiting is uniform, and faults are messages.** There are no asynchronous signals. A child's
  exit, a timer, readiness, memory pressure and an interrupt or request to terminate are signals
  on objects, all waited on through ports. A fault is a message on a channel to the process's own handler, a debugger or the
  Loader, which sees a crash with the process's other threads already stopped and gives it to
  the [crash reporter](services/crashreporter.md); `sigaction` for faults is built on it.

## What is here

| Area | Highlights | Read more |
|---|---|---|
| Kernel | x86-64 and AArch64, SMP, a fair scheduler with priority levels, compressed memory, suspend to RAM | [kernel/](kernel) |
| Boot | Its own UEFI loader on the PC, booting from disk, USB or the network; an installer with A/B system slots | [kernel/boot.md](kernel/boot.md) |
| Drivers | NVMe, AHCI, xHCI and USB input, virtio, HD audio, Realtek Ethernet, Intel Wi-Fi (OpenBSD's 802.11 stack and `iwm`), I2C touchpads, an AMD GPU driver with display and Vulkan through Mesa's RADV | [drivers/](drivers/README.md) |
| Storage | desktopfs, a copy-on-write file system with snapshots and a sealed, read-only system volume; FAT; tmpfs | [services/storage.md](services/storage.md) |
| Networking | TCP/IP on lwIP, DHCP, DNS, TLS through OpenSSL | [services/network.md](services/network.md) |
| Graphics and UI | A compositor that can draw on the GPU, a native UI framework drawing with Skia, HarfBuzz and ICU for text | [library/ui.md](library/ui.md) |
| User space | mlibc, libc++, dynamic linking, a settings system, an SDK for building programs outside the tree | [library/](library/README.md) |
| Ports | zsh, toybox, Python, OpenSSH, curl, jq, SQLite | [ports/](ports) |

### Settings

Every setting is described by a schema. Settings come in domains, such as `system.display` or
`system.appearance`, and each domain ships a JSON Schema that declares every key's type, limits
and default. The schema is the system's layer of defaults. A person's changes live on the user
volume in a small JSON file per domain, such as `/User/Settings/System/Display.json`, which holds
only what differs and is merged over the defaults. Applications declare their own domains the
same way, with a schema in their bundle.

There are three ways to change a setting, and all of them write that same file:

- **The Settings window**, which is generated from the schemas: adding a property to a schema is
  all it takes to put a control for it on screen.
- **The `Settings` command**, as in `Settings set system.display.scale 1.5`, with `get`, `reset`,
  `remove`, `describe` and `list` beside it.
- **Any text editor**, on the JSON file itself.

However the file changes, the programs that read it see the change at once. The compositor, the
shell, the terminal, the audio, network, power, time and Wi-Fi services, and every application's
appearance follow their domains' files and apply a new value as soon as it is saved, with no
restart. A value the schema does not allow is refused, whether it comes from the command line,
the window or an edited file: `Settings set system.display.scale 9` fails, since the schema caps
the scale at 4, and an edited file that breaks the schema leaves the running values as they
were. See [library/settings.md](library/settings.md).

### More software

The ports above are part of the system image. Software that is not lives in the separate
[DesktopOS-Ports](https://github.com/<owner>/DesktopOS-Ports) repository, which builds with the
[SDK](library/sdk.md) and installs each port as an application bundle on the user volume. It
holds a VNC client, git, the Quake3e engine for Quake III Arena, and Doom, and grows as more
software is brought over.

### Where it runs

- **QEMU**, on both architectures: the `q35` PC and the AArch64 `virt` board, with virtio
  devices or, with `--hardware`, emulated SATA, PS/2 and USB devices instead.
- **An HP EliteBook 745 G6** (AMD Ryzen 5 PRO 3500U), which is what the hardware drivers were
  written for: display, backlight, battery, Wi-Fi, Ethernet, audio, touchpad and suspend all work
  on it. Other PCs are untested; the system needs drivers for their disk and input devices, and
  without a GPU driver it draws on the UEFI framebuffer.
- **Raspberry Pi** bring-up is under way but incomplete.

## Security

[security.md](security.md) describes the security model: its threat model, the rule that decides
what each program may reach, and which parts are built. In it, the principal is the
application, there are no user accounts, and a person consents by approving an application once
and by choosing files in dialogs the system draws; the one question asked while programs run is
whether a sandbox may use one of the person's keys or passwords, the first time it tries.

What is built:

- **Bounded launches.** A program never starts another with more than it has itself, and one
  without a manifest has its launcher's authority.
- **Opening.** The desktop opens applications as themselves, seeing only their own data, what
  their manifests declare and the files a person picks for them in a file dialog.
- **Sandboxes.** A terminal or the `sandbox` command runs programs under a profile that limits the
  services they open, the files they see and their network reach.
- **Network reach.** A program reaches the internet and the local network only where it was
  granted each, and other programs' servers on loopback only within its sandbox.
- **Executable memory.** Writable memory becomes executable only for a program whose manifest
  declares `jit`.
- **Approval.** An installed application reaches the internet, the local network, Wi-Fi, the GPU
  and folders of the person's files only as a person approved on its review sheet, shown on a
  trusted path no other program can draw over, and the Privacy page takes it back.
- **Keys.** A key agent holds the person's SSH keys and signs with them for programs, which never
  read them; a sandbox can be given one key, and asks the person before its first use. It keeps
  Git's and curl's passwords the same way, and the Wi-Fi networks' keys for the wireless service
  alone.

Not yet built are application identity by signing key and quarantine of what sandboxed programs
write. Outside a sandbox or an opened application, nothing is a boundary a hostile program could
not get around:

- Any program started from a full-access terminal can read and write any file. There are no owners
  or permission bits.
- The launcher's Run row and terminals start programs with full access, or a terminal's profile, so
  whatever can drive them can too.
- Anything that can write to the user volume can change what system applications run.
- Drivers run in user space, but a device no IOMMU translates, as on a machine booted with
  `iommu=0`, can reach all of physical memory and raise any interrupt, and even a translated one
  can hand its driver malformed data ([kernel/iommu.md](kernel/iommu.md#what-a-translation-does-not-cover)).

[library/loader.md](library/loader.md#limitations) lists where declared use stops.

## Building

### Requirements

The build has been developed and tested only on **macOS on Apple silicon**. The build compiles
its own LLVM, so the host compiler matters only for that step, but the tooling assumes Homebrew
and has not been tried on Linux.

- Xcode or its command-line tools
- [Homebrew](https://brew.sh) packages:

  ```bash
  brew install cmake ninja meson qemu mtools capnp glslang pkgconf nasm python@3.15
  ```

  `brew install llvm ruff` adds the formatters the commit hook runs, and `dnsmasq` is needed only
  to boot a physical PC over the network.
- Python 3.15, the version of the CPython submodule, in a virtual environment at `.venv` with the
  build's Python packages:

  ```bash
  python3.15 -m venv .venv
  ```

  ```bash
  .venv/bin/pip install pycapnp PyYAML Mako packaging
  ```

- About 20 GB of disk for the submodules, the toolchain and one build directory per architecture
  and mode.

### Getting the source

The submodules under `external/` are fetched at depth one, without their history. LLVM alone
would otherwise be several gigabytes.

```bash
git clone https://github.com/<owner>/DesktopOS.git
```

```bash
git -C DesktopOS submodule update --init --recursive --depth 1
```

Run `tools/setup-hooks.sh` once to format staged files on every commit.

### The toolchain

DesktopOS is compiled by a clang and lld built from `external/llvm-project` with a patch adding
the `desktopos` target. Build it once, and again whenever the submodule or the patch moves. The
first build takes a while.

```bash
tools/toolchain.py build
```

See [toolchain/README.md](toolchain/README.md).

### Running

[tools/run.py](tools/run.py) configures a build directory, builds it and boots it in QEMU. Put the
virtual environment first on `PATH` so that build steps running Python find the right one:

```bash
export PATH=$PWD/.venv/bin:$PATH
```

Boot the desktop in a window:

```bash
tools/run.py production x86_64
```

Run the test suite with no window; this prints the debug console and exits non-zero if a test
fails or the kernel panics:

```bash
tools/run.py test x86_64 --headless
```

Use `aarch64` in place of `x86_64` for the ARM build. `tools/run.py --help` lists the other
options, such as `--hardware`, `--audio`, `--usb-image` and `--fresh`.

[tools/drive.py](tools/drive.py) boots the desktop with no window and drives it from JSON steps
that wait for the console, type, click, resize the display and take screenshots; it checks the
golden images described in [tools/drive/README.md](tools/drive/README.md).

### The build directories

```
build/<arch>/          the Meson build of one architecture, for both modes
build/toolchain/       the toolchain; see toolchain/README.md
out/<arch>/sdk/        the SDK, the same for both modes; see library/sdk.md
out/<arch>/<mode>/     a mode's boot disk and volumes, and the logs of its runs
```

One build per architecture makes the media of both modes, `test` and `production`, from the
same sources and the same upstream libraries, which are compiled once. The modes differ in the
kernel, which defines `DBG` in the test mode, in whether first-party code carries
[undefined behavior checks](#undefined-behavior-checks), in the program the Loader starts (the
test suite or the shell), in the log level, and in whether the suite and its fixtures are
installed. Everything a mode
installs, and its own kernel, are built under names starting with the mode (`test-Kernel`,
`production-Desktop.img`), and staged without it in `out/<arch>/<mode>`, which is where
`tools/run.py` boots them and keeps `run.log`. The QEMU arguments for each of the machine's device
sets (`qemu-command*.txt`) are staged beside them, so the directory boots on its own:
`tools/run.py --no-build` boots it as it is, without configuring or building, on a machine with a
copy of the repository that has `out/` and QEMU but no `build/`.

A program the test media hold alone, like the suite, is built just once, under its plain name;
one both modes hold has a build of each, the test one with `test-` in front.
A plain `ninja -C build/<arch>` builds and stages both modes; `test-system` and
`production-system` are one mode's boot disk and volumes. The PC's other boot media are
`<mode>-usb` (`Desktop.usb`, which `tools/deploy.py` writes), `<mode>-ramdisk` (`RamDisk.disk`)
and `<mode>-netboot` (`Netboot/`, which `tools/netboot.py` and `tools/publish.py` serve). The
tools build through these targets while holding the directory's build lock
([tools/buildlock.py](tools/buildlock.py)); a plain `ninja` does not wait for it.

### Undefined behavior checks

First-party code on the test media, the kernel, the programs and the libraries in `library/`, is
built with `trap_sanitizer_flags` from [meson.build](meson.build): UBSan's undefined behavior
checks, which execute a trap instruction instead of calling a runtime, so nothing needs adding to
link them. A failed check arrives as an exception, in a report `tools/faults.py` resolves
to the failing line, since the checks are kept unmerged: a breakpoint exception on aarch64 (`brk`)
and an invalid opcode exception on x86_64 (`ud1`); in the kernel, a panic naming the same. The
`undefinedBehaviorChild` test confirms the trap is reached. Checks are off in production, which
ships the plainly built programs and libraries.

Upstream code carries no checks: the ported libraries and programs, mlibc, mimalloc and the
generated schema code. `library/base/mlibc/allocator.cpp` is ours but replaces a file in mlibc's
own source groups, so it is built with them, unchecked.

What is in `out/` is a copy, made by [tools/stage.py](tools/stage.py) on every build, which costs
nothing on APFS. A file only the build writes, such as `Desktop.img`, is copied again whenever
the build's or the copy changed: `tools/run.py` writes each run's kernel command line into the
copy of the boot disk. A volume the machine writes, `Data.img`, `UsbTest.img` and the PC's
`Uefi-vars.fd`, is kept across runs and replaced only when the build makes a new one, which
discards what earlier runs wrote; `tools/run.py --fresh` replaces `Data.img` sooner, and a test
run always starts with a new `UsbTest.img`. The next build stages a removed `out/<arch>/<mode>`
again. The SDK is written straight into `out/<arch>/sdk`, so after removing it, the next
`tools/run.py` run, or deleting `build/<arch>/sdk.stamp`, has the build write it again.

### Real hardware

[tools/deploy.py](tools/deploy.py) writes a build to a USB stick on macOS and refreshes one
without rewriting it; `tools/deploy.py --help` lists its actions:

```bash
tools/deploy.py write production --disk /dev/disk4
```

[kernel/boot.md](kernel/boot.md) covers booting a PC over the network and installing to an
internal disk with `sysinstall`.

## Documentation

Documentation lives beside the code it describes rather than in a separate tree. Good places to
start:

- [kernel/boot.md](kernel/boot.md): how each machine boots, and the volumes it mounts
- [drivers/README.md](drivers/README.md): how drivers are found, started and given access
- [library/loader.md](library/loader.md): starting programs, dynamic linking and declared use
- [services/storage.md](services/storage.md): desktopfs and the system and user volumes
- [library/ui.md](library/ui.md): the UI framework, and [library/ui/style.md](library/ui/style.md)
  for the visual style
- [library/sdk.md](library/sdk.md): building programs outside the tree
- [apps/testsuite/README.md](apps/testsuite/README.md): the system tests
- [library/trace.md](library/trace.md): measuring where time goes

[AGENTS.md](AGENTS.md) holds the conventions for working in the tree, for people and coding
agents alike.

## Contributing

Pull requests are welcome, though I am not actively looking for contributors.
[CONTRIBUTING.md](CONTRIBUTING.md) says what to expect and how to send a change or report a bug.

## License

DesktopOS is released under the [MIT License](LICENSE).

The software in `external/` is under its own licenses; the files in `ports/` that build it into
the system are DesktopOS's own. Files elsewhere that carry another copyright notice, such as
the parts of the AMD GPU driver taken from Linux's amdgpu, keep their own license too. The fonts
in [fonts/](fonts/README.md) are under the SIL Open Font License, and the device firmware in
[firmware/](firmware/README.md) may be redistributed only unmodified, under the license beside it.

### Licenses

A system image carries what the licenses of the code built into it require of a binary copy, under
`/Desktop/Licenses`: DesktopOS's own license as `DesktopOS`, and an entry named after each
third-party component. [meson.build](meson.build) lists them, at `license_files`. An entry is the
upstream project's license file where it has one naming its copyright holders. The OpenBSD
sources, Mesa, libdrm, Python's HACL\* hashes and the files of the AMD GPU driver that take from
Linux's amdgpu instead carry a notice in each file, which
[tools/license_notices.py](tools/license_notices.py) collects; for Mesa and libdrm, from just the
sources the Vulkan drivers are linked from. Each font's license is
installed beside it in `/Desktop/Fonts`, and covers the kernel console's bitmap font, which is
derived from Cascadia Code; each firmware file's is beside it in `/Desktop/Firmware`.

Code added to the image needs an entry unless its license asks nothing of a binary copy. These
components need none:

| Component | Why |
|---|---|
| LLVM's compiler-rt builtins, linked into every program, and llvm-libc, linked into the kernel | Apache-2.0 WITH LLVM-exception, whose exception waives the attribution conditions for portions of LLVM that compiling embeds in an object. libc++, libc++abi and libunwind are installed as libraries of their own, so their licenses are included. |
| Boost | BSL-1.0 requires its notice only in source copies, not in machine-executable object code. |
| zlib, libpng | Their licenses require the notice only in source distributions. |
| toybox | 0BSD. |
| tz | Public domain. Its BSD-licensed `date.c` and `strftime.c` are not built, and its code runs only on the build machine. |
| freestnd-cxx-hdrs | GCC's freestanding headers, whose GCC Runtime Library Exception lets the code compiled from them be distributed on any terms. |

As the FreeType License requires: portions of this software are copyright © 2026 The FreeType
Project (www.freetype.org). All rights reserved. As libjpeg-turbo's license requires: this
software is based in part on the work of the Independent JPEG Group.
