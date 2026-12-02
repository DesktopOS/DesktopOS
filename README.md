# DesktopOS

DesktopOS is a desktop operating system written from the ground up: its own kernel, drivers,
file system, window system and UI framework, with enough POSIX on top that zsh, Python, OpenSSH,
git and Chromium run on it. It boots on 64-bit PCs and ARM machines, in QEMU and on a real laptop.

![Terminal, Files and Settings tiled on one workspace](artwork/screenshot.png)

Underneath, it is not a Unix. Starting from nothing left room for decisions that mainstream systems
can no longer make: authority belongs to applications rather than user accounts, drivers and file
systems are ordinary programs, the system is one sealed image that a person's data lives apart
from, and nothing has to stay compatible with what came before.

It is a personal project and a working system, not a product. It began in 2003 as a boot sector
on a floppy disk image, and most of what is here was written in 2026 with the help of AI coding
agents ([Background](#background)). Nothing about it is stable: the whole system is built from
this repository, so any interface can change in a single commit.

> [!WARNING]
> DesktopOS is an experiment. Do not use it in production, trust it with data you cannot afford
> to lose, or rely on it for anything that matters. Its file system is young, on-disk formats
> change without migration, and its security model is only partly built (see [Security](#security)). Keep
> backups of anything you put on it, and of any disk you install it beside another system on.

## At a glance

- **Real software runs on it.** zsh, Python 3.15, OpenSSH, curl and SQLite are part of the system
  image. Git, FFmpeg, programs written in Rust, Chromium, Doom and Quake III Arena install as
  application bundles ([More software](#more-software)).
- **Real hardware runs it.** On an HP EliteBook it drives the display and the AMD GPU, with Vulkan
  through Mesa's RADV, and Wi-Fi, Ethernet, audio, the touchpad, the battery and suspend to RAM
  ([Where it runs](#where-it-runs)).
- **The desktop is for the keyboard.** Windows tile into stacks on workspaces, a launcher is a
  keystroke away, and the look is a late-1990s desktop redrawn as vectors.
- **A coding agent can be boxed in with one command.** `sandbox Agent <command>` gives a program
  one project folder and the internet, and none of your other files, with no container to set up.
- **It is one tree you can read.** The kernel, the drivers, the desktop and the patched LLVM that
  compiles them are in this repository, with the design written down in Markdown beside the code
  ([Documentation](#documentation)).
- **You can boot it in a few commands**, on a Mac with Apple silicon ([Try it](#try-it)).

## Philosophy

- **One system, one repository.** The kernel, drivers, services, libraries, applications, ports
  of outside software and the compiler that builds them all live here and move together. There are
  no external users to stay compatible with, so the best design wins over the existing one, even
  when it breaks everything that uses it.
- **Small kernel, everything else a program.** The kernel provides threads, address spaces,
  memory, interrupts and a handful of kernel objects reached through handles with rights.
  Drivers, file systems, networking, the compositor and the rest run as user-space services that
  talk over Cap'n Proto RPC on kernel channels.
- **Familiar from above, its own design underneath.** Programs get a C library (mlibc), libc++
  and enough POSIX to port real software, but the system underneath is not Unix: there is no
  `fork` or `exec`, programs start through the Loader with `posix_spawn`, and paths, devices and
  settings are organized the system's own way.
- **One person's computer, for a power user.** DesktopOS is designed for a single user at a
  keyboard and mouse, not for several people sharing a machine or for touch. That keeps the
  system simpler, and frees it to favor speed and control over hand-holding. Where a guarantee
  would cost a person's time again and again, the guarantee gives way: a person approves an
  application once rather than answering prompts as it runs, and a program built and run from a
  terminal needs no approval at all.
- **Consistent and polished.** Power-user does not mean rough. The applications the system
  ships are built from one UI framework and one visual style, so controls look and behave the
  same everywhere, down to their margins.
- **A sealed system, a separate user.** The system is one read-only image, identified by a digest
  of its contents (its seal), so the system that boots is exactly the one that was built.
  Everything that belongs to the person lives apart from it on a user volume, and replacing the
  system never touches that. The same image runs from a USB stick, an internal SSD or a network
  boot.
- **Measured, tested and documented.** A test suite runs inside the OS, on both architectures,
  with virtual and emulated real devices. Tracing shows where time goes. Design decisions and how
  each part works are written down in Markdown beside the code they describe.

## How the design differs

Starting from nothing let DesktopOS build in properties that mainstream systems retrofit or lack.

| | A familiar design | DesktopOS |
|---|---|---|
| **Authority** | Belongs to a user account. A program can do whatever its user can, unless a sandbox is added around it. | Belongs to the application. A program has what started it, narrowed by its manifest, so an exploited `curl` reaches the network and nothing else. There are no user IDs, file owners or permission bits. |
| **Starting a program** | On Unix, `fork` copies the parent, and the child inherits what it had open. | The Loader builds each process from nothing, so a child holds only what it was given. `posix_spawn` is built on that. |
| **Drivers and file systems** | Mostly kernel code, with the kernel's reach. | User-space programs. A device an IOMMU translates reaches only the memory allocated for it. |
| **Confinement** | Often remaps paths, so a file has one name inside a sandbox and another outside. | A sandboxed program sees subtrees of the one namespace at their real paths, and the rest is missing. A path means the same thing in every process and every log. |
| **Consent** | Prompts while programs run. | A person approves an application once, and gives it files by choosing them in dialogs the system draws. A use a program did not declare is refused, not asked about. |
| **Asynchronous events** | Signals interrupt a thread wherever it happens to be. | There are no asynchronous signals. A child's exit, a timer, readiness, memory pressure and a request to terminate are all waited on through ports, and a fault is a message on a channel. |
| **The system's files** | Installed in place, and changed in place by updates and packages. | One read-only image identified by a digest of its contents, with the person's home directory, settings, fonts and applications on a separate user volume. An installed PC pulls a newer image from a web server in seconds. |
| **Settings** | Registries, dotfiles and a format per application. | Every setting is described by a JSON Schema. The Settings window is generated from the schemas, a value they do not allow is refused, and running programs apply a change as soon as it is saved. |

A few more that have no short contrast:

- **Services know who is calling.** A service acting for its callers, such as the Logger or the
  compositor, takes the caller's identity from the connection the Loader named, never from a
  message, so a program cannot log as another or borrow authority by claiming to be someone else.
- **Files are memory.** A file is a pageset that a user-space file system fills on demand, so file
  systems outside the kernel share its one page cache. Pipes, window buffers, shared memory and
  device buffers are the same kind of object.
- **Address space has rights too.** Reservations are handles with rights, so a region can be
  made that never holds executable code, and only a program whose manifest declares `jit` can make
  writable memory executable.
- **Memory is charged to whoever causes it.** The kernel objects a program creates, such as queued
  messages and handles, count against its own limit, each window's buffers are charged to the
  program drawing it rather than the compositor, and GPU memory to the program that has the
  driver allocate it, so the out-of-memory killer counts them where they belong.
- **A crash is caught whole.** A fault goes to the process's own handler, a debugger or the
  Loader, which sees it with the process's other threads already stopped and gives it to the
  [crash reporter](services/crashreporter.md); `sigaction` for faults is built on the same channel.

## What is here

| Area | Highlights | Read more |
|---|---|---|
| Kernel | x86-64 and AArch64, SMP, a fair scheduler with priority levels, compressed memory, suspend to RAM | [kernel/](kernel) |
| Boot | Its own UEFI loader on the PC, booting from disk, USB or the network; an installer with A/B system slots | [kernel/boot.md](kernel/boot.md) |
| Drivers | NVMe, AHCI, xHCI and USB input, virtio, HD audio, Realtek Ethernet, Intel Wi-Fi (OpenBSD's 802.11 stack and `iwm`), I2C touchpads, an AMD GPU driver with display and Vulkan through Mesa's RADV | [drivers/](drivers/README.md) |
| Storage | desktopfs, a copy-on-write file system with snapshots and a sealed, read-only system volume; FAT; tmpfs | [services/storage.md](services/storage.md) |
| Networking | TCP/IP on lwIP, DHCP, DNS, TLS through OpenSSL | [services/network.md](services/network.md) |
| Graphics and UI | A compositor that can draw on the GPU, a native UI framework drawing with Skia, HarfBuzz and ICU for text | [services/windows.md](services/windows.md), [library/ui.md](library/ui.md) |
| Desktop | Workspaces, tiled stacks and floating windows; a launcher; Terminal, Files, Editor, Activity and Settings | [apps/](apps), [services/terminal.md](services/terminal.md) |
| User space | mlibc, libc++, dynamic linking, a settings system, an SDK for building programs outside the tree | [library/](library/README.md) |
| Ports | zsh, toybox, Python, OpenSSH, rsync, curl, jq, SQLite | [ports/](ports) |

### More software

The ports above are part of the system image. Software that is not lives in the separate
[DesktopOS-Ports](https://github.com/<owner>/DesktopOS-Ports) repository, which builds with the
[SDK](library/sdk.md) and installs each port as an application bundle on the user volume. It
holds Chromium, Git, FFmpeg, a VNC client, eza (a Rust program), the Quake3e engine for
Quake III Arena, and Doom, and grows as more software is brought over.

### Where it runs

- **QEMU**, on both architectures: the `q35` PC and the AArch64 `virt` board, with virtio
  devices or, with `--hardware`, emulated SATA, PS/2 and USB devices instead.
- **An HP EliteBook 745 G6** (AMD Ryzen 5 PRO 3500U), which is what the hardware drivers were
  written for: display, backlight, battery, Wi-Fi, Ethernet, audio, touchpad and suspend all work
  on it. Other PCs are untested; the system needs drivers for their disk and input devices, and
  without a GPU driver it draws on the UEFI framebuffer.
- **Raspberry Pi** bring-up is under way but incomplete.

## Try it

There are no images to download: trying DesktopOS means building it. The build has been developed
and tested only on **macOS on Apple silicon**. It assumes Homebrew and has not been tried on Linux.

Expect the first build to take a while, since it compiles its own LLVM before it compiles the
system, and to use about 35 GB of disk for one architecture: 18 GB for the toolchain and its build,
9 GB for the architecture's build directory, and the rest for the submodules and the media
(measured with `du` on 2026-11-12).

1. Install Xcode or its command-line tools, [Homebrew](https://brew.sh), and the packages the
   build uses:

   ```bash
   brew install cmake ninja meson qemu mtools capnp glslang spirv-llvm-translator pkgconf nasm python@3.15
   ```

2. Get the source. The submodules under `external/` are fetched at depth one, without their
   history; LLVM alone would otherwise be several gigabytes.

   ```bash
   git clone https://github.com/<owner>/DesktopOS.git
   ```

   ```bash
   cd DesktopOS
   ```

   ```bash
   git submodule update --init --recursive --depth 1
   ```

3. Make a Python environment for the build, with Python 3.15, the version of the CPython
   submodule, and put it first on `PATH` so that build steps running Python find it:

   ```bash
   python3.15 -m venv .venv
   ```

   ```bash
   .venv/bin/pip install pycapnp PyYAML Mako packaging
   ```

   ```bash
   export PATH=$PWD/.venv/bin:$PATH
   ```

4. Build the toolchain: clang and lld from `external/llvm-project`, patched to add the `desktopos`
   target ([toolchain/README.md](toolchain/README.md)). This is needed once, and again whenever
   the submodule or the patches move.

   ```bash
   tools/toolchain.py build
   ```

5. Build the system and boot the desktop in a QEMU window:

   ```bash
   tools/run.py production aarch64
   ```

   On Apple silicon the `aarch64` build runs on the Mac's own processor through the Hypervisor
   framework. `x86_64` in its place builds the PC, which QEMU has to emulate.

### Once it boots

The bar across the top holds a button for each workspace, the launcher's icon, icons that open a
Terminal and Files, the current window's name, and the volume and clock. Windows are tiled: the
screen is divided into stacks, a stack shows one of its windows with the others as tabs in its
caption, and a new window opens as a tab of the focused stack.

| Keys | What they do |
|---|---|
| Super+Space | Open the launcher: applications, workspaces, settings and power, searched as you type |
| Super+Left, Right, Up or Down | Focus the stack on that side |
| Super+Shift+Left, Right, Up or Down | Move the focused window one step that way; out of a stack it shares, that halves the stack |
| Super+Page Down, Super+Page Up | Show the next or previous tab of the focused stack |
| Super+F | Float the focused window, or put it back in the layout |
| Super+1 to Super+9 | Show that workspace |
| Super+Q | Close the focused window |

[services/windows.md](services/windows.md#layout-and-decorations) has the rest. Some things to try
in a Terminal:

- Change a setting and watch it apply. Window frames, the bar and the system's own programs redraw
  in the new colors at once, and the same key is a control in the Settings window and a line in a
  JSON file under `/User/Settings` ([library/settings.md](library/settings.md)):

  ```
  Settings set system.appearance.scheme Graphite
  ```

  `Settings set system.display.brightness 150` is refused, since the schema caps the brightness at
  100, and `Settings reset system.appearance.scheme` puts the default colors back.
- Confine a command. Compare `ls /User/Home` with the same command under the `Agent` profile, which
  sees the system, one project folder and nothing else of the home directory. What it may not see
  is absent, not forbidden:

  ```
  sandbox Agent ls /User/Home
  ```

  `sandbox` with no arguments lists the profiles, which are themselves a setting
  ([library/loader.md](library/loader.md#sandbox-profiles)).
- Use the network, which reaches the internet through QEMU's own: `curl -I https://example.com`
  answers over TLS, and `ssh` and `python` are there too.

### Testing and measuring

The test suite runs inside the OS. This builds the test media, boots them with no window, prints
the debug console and exits non-zero if a test fails or the kernel panics:

```bash
tools/run.py test aarch64 --headless
```

`tools/run.py --help` lists the other options, such as `--hardware`, `--audio`, `--usb-image`,
`--fresh` and `--trace`, which reports where the time went ([library/trace.md](library/trace.md)).
[tools/drive.py](tools/drive.py) boots the desktop with no window and drives it from JSON steps
that wait for the console, type, click, resize the display and take screenshots; the picture above
was taken with it. [building.md](building.md) describes the build directories and the two modes.

### Real hardware

A PC needs UEFI firmware and a processor with the x86-64-v3 instructions; see
[Where it runs](#where-it-runs) for what has drivers. [tools/deploy.py](tools/deploy.py) writes a
build to a USB stick on macOS and refreshes one without rewriting it; `tools/deploy.py --help`
lists its actions:

```bash
tools/deploy.py write production --disk /dev/disk4
```

[kernel/boot.md](kernel/boot.md) covers booting a PC over the network, which also needs
`brew install dnsmasq`, and installing to an internal disk with `sysinstall`.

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
- **Approval.** An installed application reaches the internet, the local network, Wi-Fi, input
  devices and folders of the person's files only as a person approved on its review sheet, shown
  on a trusted path no other program can draw over, and the Privacy page takes it back.
- **Boot partitions.** The EFI system partitions, which hold the loader, the kernel and the
  command line, are written only by the system's installer, and by an application only in a file a
  person chose for it in a file dialog and then allowed on the trusted path, so nothing a person
  runs changes what the machine starts without asking them.
- **Keys.** A key agent holds the person's SSH keys and signs with them for programs, which never
  read them; a sandbox can be given one key, and asks the person before its first use. It keeps
  Git's and curl's passwords the same way, the Wi-Fi networks' keys for the wireless service
  alone, and the Bluetooth bonds for the bluetooth service alone.

Not yet built are application identity by signing key and quarantine of what sandboxed programs
write. Outside a sandbox or an opened application, nothing is a boundary a hostile program could
not get around:

- Any program started from a full-access terminal can read and write any file, but for the key
  agent's store, which it cannot read, and the boot partitions and the policy service's answers,
  which it cannot write. There are no owners or permission bits.
- The launcher's Run row and terminals start programs with full access, or a terminal's profile, so
  whatever can drive them can too.
- Anything that can write to the user volume can change what system applications run.
- Drivers run in user space, but a device no IOMMU translates, as on a machine booted with
  `iommu=0`, can reach all of physical memory and raise any interrupt, and even a translated one
  can hand its driver malformed data ([kernel/iommu.md](kernel/iommu.md#what-a-translation-does-not-cover)).

[library/loader.md](library/loader.md#limitations) lists where declared use stops.
[hardening.md](hardening.md) describes what limits the reach of a memory safety bug: the kernel
refusing user memory, stack canaries, bounds-checked containers, address randomization and guarded
allocation.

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

## Documentation

Documentation lives beside the code it describes rather than in a separate tree. Good places to
start:

- [security.md](security.md): the security model, and how much of it is built
- [hardening.md](hardening.md): exploit mitigations in the kernel and programs
- [kernel/boot.md](kernel/boot.md): how each machine boots, and the volumes it mounts
- [drivers/README.md](drivers/README.md): how drivers are found, started and given access
- [library/loader.md](library/loader.md): starting programs, dynamic linking and declared use
- [services/storage.md](services/storage.md): desktopfs and the system and user volumes
- [services/windows.md](services/windows.md): the compositor, the window layout and input
- [library/ui.md](library/ui.md): the UI framework, and [library/ui/style.md](library/ui/style.md)
  for the visual style
- [library/settings.md](library/settings.md): settings domains, their schemas and their files
- [library/sdk.md](library/sdk.md): building programs outside the tree
- [apps/testsuite/README.md](apps/testsuite/README.md): the system tests
- [fuzzing.md](fuzzing.md): randomized testing, and desktopfs's crash points
- [library/trace.md](library/trace.md): measuring where time goes
- [building.md](building.md): the build directories, the two modes and what the test mode checks

[AGENTS.md](AGENTS.md) holds the conventions for working in the tree, for people and coding
agents alike.

## Contributing

Pull requests are welcome, though I am not actively looking for contributors.
[CONTRIBUTING.md](CONTRIBUTING.md) says what to expect and how to send a change or report a bug.
Run `tools/setup-hooks.sh` once to format staged files on every commit; `brew install llvm ruff`
adds the formatters the hook runs.

## License

DesktopOS is released under the [MIT License](LICENSE).

The software in `external/` is under its own licenses; the files in `ports/` that build it into
the system are DesktopOS's own. Files elsewhere that carry another copyright notice, such as
the parts of the AMD GPU driver taken from Linux's amdgpu, keep their own license too. The fonts
in [fonts/](fonts/README.md) are under the SIL Open Font License, and the device firmware in
[firmware/](firmware/README.md) may be redistributed only unmodified, under the license beside it.
[licenses.md](licenses.md) describes the notices a system image carries for the code built into
it.

As the FreeType License requires: portions of this software are copyright © 2026 The FreeType
Project (www.freetype.org). All rights reserved. As libjpeg-turbo's license requires: this
software is based in part on the work of the Independent JPEG Group.
