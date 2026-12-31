# DesktopOS

DesktopOS is a desktop operating system written from scratch, with its own microkernel, drivers,
file system, window system and UI framework. It has enough POSIX compatibility to run software such
as zsh, Python, and Chromium while still having its own bespoke async API underneath. Linux (in a
virtual machine) is integrated for easy use of everything that hasn't been ported. It runs on
supported PCs and in QEMU: ARM and x86.

![Terminal, Files and Activity tiled on one workspace](artwork/screenshot.png)

Beneath the POSIX layer, DesktopOS has its own stance and is not a Linux/UNIX clone. Permissions
are fully application-oriented (there are no user accounts), drivers and file systems are ordinary
user-space programs, and the system itself is a sealed, read-only image. User volumes containing
personal files, apps, and settings, can be located anywhere and selected during boot, allowing for
a multi-user system without the traditional permission boundaries and headaches.

DesktopOS is a personal project that I have worked on, off and on, for more than twenty years.
Operating systems have been a lifelong interest of mine, and DesktopOS has been my outlet for
learning by doing, and trying out ideas. It has been written and rewritten many times as I've
learned new things and as hardware has advanced.

When AI came along, I felt the same loss I believe many other programmers felt, and that my passion
for coding had been taken away and ruined. However, over time I shifted my thinking and accepted
that not only is this the way things are now, whether I like it or not, but there are benefits to
be had by embracing it.

In this project, there were multi-year stretches where nothing happened at all, as other hobbies,
work and family came first. Even if I'd had the time and energy, building an operating system with
power management, 3D acceleration, the ability to run real web browsers, and all the rest was
basically an insurmountable task in the old world.

With AI, my interest in working on this was reinvigorated and now I am able to step back and guide
the architecture, user interface, make key decisions, and ask questions when something doesn't add
up, and make vastly more progress than I'd ever dreamed. The last thing the world needs is Yet
Another Operating System, but I decided that I'm having fun with it and might as well share it with
the world on the off chance anyone finds it to be interesting.

> [!WARNING]
> DesktopOS is experimental and makes no security, data integrity, or other guarantees. On-disk
> formats change without migration. Don't trust it with data you can't afford to lose.

## Highlights

- Existing software has been ported to it, and the list keeps growing. Examples include zsh,
  Vim, Python, OpenSSH, curl and SQLite, which ship in the system image, and Git, FFmpeg,
  Chromium, Tailscale, Doom and Quake III Arena, which install as application bundles, along with
  programs written in Rust and Go ([More software](#more-software)).
- Windows come back where they were after a restart, including Terminals, Chromium and Linux
  programs, and an application that crashes keeps its windows.
- Linux programs run beside native ones. The system has its own hypervisor, and `linux` runs a
  command or a shell in Debian or another distribution's image. The windows of Linux's graphical
  programs show up alongside native windows, including GPU acceleration.
  ([Linux programs](#linux-programs)).
- It runs on supported PCs with full GPU acceleration on AMD and Intel graphics, including Vulkan
  through Mesa and hardware video decoding, along with Wi-Fi, Ethernet, Bluetooth, sound, cameras
  and the touchpad ([Where it runs](#where-it-runs)).
- Windows can tile, stack or float in workspaces, and a launcher is one keystroke away. The look
  harkens back to late 90s/early 2000s UI, optimized for keyboard and mouse, but with modern
  improvements like scaling for high resolution displays, VRR, HDR, and wide color gamut support.
- Every setting is described by a JSON Schema. The Settings window is generated from the schemas,
  the Settings command reads and writes the same keys, and the values are JSON files under
  `/User/Settings` that you can edit by hand. A change made any of those ways takes effect in
  running programs as soon as it is saved.
- Security boundaries and file sandboxing are built in, without the usual friction. An
  application reaches only its own data and the files and folders you give it, and a key agent
  holds your keys and passwords so that no program reads them. You approve an application once,
  prompts after that are rare, and there is no administrator password to type. The terminal is
  still a full shell, and `sandbox Agent <command>` confines a program such as a coding agent to
  one project folder ([Security](#security)).
- The kernel, the drivers, the desktop and the patched LLVM toolchain all live in this
  repository, with the design documented in Markdown next to the code
  ([Documentation](#documentation)).
- Each release has images that run in UTM or QEMU and boot a PC from a USB stick
  ([Try it](#try-it)), and a few commands build it from source ([Build it](#build-it)).

## What's included

| Area | Highlights | Read more |
|---|---|---|
| Kernel | x86-64 and AArch64, SMP, a fair scheduler with priority levels, compressed memory, suspend to RAM, virtual machines on AMD's SVM, Intel's VMX and AArch64's EL2 | [kernel/](kernel) |
| Boot | UEFI loader on the PC, booting from disk, USB or the network; Setup, which prepares a disk and installs into A/B system slots | [kernel/boot.md](kernel/boot.md), [apps/setup](apps/setup/README.md) |
| Drivers | NVMe, AHCI, xHCI with USB input, storage, Ethernet, sound and cameras, virtio, HD audio, Realtek Ethernet, Intel Wi-Fi (OpenBSD's 802.11 stack, `iwm` and `iwx`), Bluetooth input devices and headphones, microphones, touchpads and touchscreens over I2C, game controllers, a TPM; GPU drivers for AMD and Intel, with display, Vulkan through Mesa's RADV and ANV, and video decoding | [drivers/](drivers/README.md) |
| Storage | desktopfs, a copy-on-write file system with snapshots, encryption and a sealed, read-only system volume; FAT; tmpfs; SMB shares | [services/storage.md](services/storage.md), [services/smb.md](services/smb.md) |
| Networking | TCP/IP on lwIP, DHCP, DNS, TLS through OpenSSL, SSH in both directions, VPN clients as installed applications | [services/network.md](services/network.md), [services/ssh.md](services/ssh.md) |
| Graphics and UI | A compositor that draws on the GPU where there is a driver for it, a native UI framework that draws with Skia, and text through HarfBuzz and ICU | [services/windows.md](services/windows.md), [library/ui.md](library/ui.md) |
| Linux | Debian and other distributions' images in a virtual machine, with shared folders, windows, sound, the GPU and Docker's engine; isolated machines with a folder and a list of hosts each | [services/vms.md](services/vms.md) |
| Media | A media engine for pictures, audio and video, HDR, and VA-API for decoding on the GPU | [library/media/README.md](library/media/README.md), [drivers/video.md](drivers/video.md) |
| Desktop | Workspaces, tiled stacks and floating windows; a launcher; windows that come back after a restart; Terminal, Files, Editor, Viewer, Camera, Activity, Setup and Settings | [apps/](apps), [services/terminal.md](services/terminal.md), [services/restore.md](services/restore.md) |
| User space | mlibc, libc++, dynamic linking, a settings system, an SDK for building programs outside the tree | [library/](library/README.md) |
| Ports | zsh, toybox, Vim, Python, OpenSSH, rsync, curl, jq, SQLite and lldb-server, plus the libraries the rest of the system builds on, such as Mesa, Skia and ICU | [ports/](ports) |

### More software

The ports in the table ship in the system image. Other software lives in the separate
[DesktopOS-Ports](https://github.com/desktopos/DesktopOS-Ports) repository, which builds against
the [SDK](library/sdk.md) and installs each port as an application bundle on the user volume. So
far it has Chromium, Git, FFmpeg and a media extension built from it, Tailscale and fzf (written
in Go), eza (written in Rust), a VNC client, the Quake3e engine for Quake III Arena, Doom, QEMU
(which runs Windows 11 on an x86 PC), and Linux itself with Docker's command, and more is added as it
is ported. Each release has a set of them built for it, which a running system installs with one line
([Installing more software](#installing-more-software)).

### Linux programs

Seamless Linux virtualization allows running practically any Linux program, whether it's a CLI
utility or a game delivered via Steam. Whether it's clipboard integration or 3D acceleration, the
experience of running Linux apps is made as transparent and easy as possible. The broader OS
security principles still apply; for instance, Linux only sees the parts of the file system you
share with it, and most apps use the native file open/save dialogs to make this easy.
The `linux` command starts a virtual machine and launches an application or shell. The environment can be
installed via:

```
curl -L https://github.com/DesktopOS/DesktopOS-Ports/releases/download/$(uname -r)/Linux-$(uname -r)-$(uname -m).tar.gz | tar -xz -C /User/Apps
```

The first time, `linux` offers to download Debian 13 from Docker Hub, and `--environment` allows
another image to be named, Docker-style:

```bash
linux cat /etc/os-release
```

![Blender from Debian, with the DesktopOS mark modeled in it, beside a native Terminal and Files, which shows Linux's home directory](artwork/screenshot-linux.png)

- **Files.** The command starts in the folder it was run from, which the system asks you before
  sharing. Linux's own home directory is on the desktop at `/Volumes/Linux`.
- **Windows and sound.** Wayland and X11 programs open windows that tile, tab and take the clipboard
  and dropped files as any other. They appear in the launcher after installation. Their tray icons
  are on the bar, and their notifications are shown on their windows.
- **The GPU.** On a supported PC, Linux's programs draw and decode video with the GPU, through Mesa's
  drivers and VA-API. Steam runs, with game controllers.
- **Servers and Docker.** What listens in Linux is on `localhost`, and Docker's engine is at
  `/dev/docker`, where the `docker` port finds it.
- **Isolation.** `linux --isolated NAME` runs a command in a machine of its own, which sees one
  project folder and, with `--host`, reaches only the hosts you allow.
- **Idle cost.** An idle Linux pauses after 30 seconds and is saved after five minutes, and a saved
  one resumes in place of booting.

It needs a processor with SVM or VMX. When DesktopOS is itself in a virtual machine, that has to nest
others: KVM can on Linux, and on a Mac QEMU can from the M3 with macOS 15, but not UTM.
[services/vms.md](services/vms.md) describes all of it and
[what does not work](services/vms.md#limitations).

### Where it runs

- **QEMU**, on both architectures: the `q35` PC and the AArch64 `virt` board, with virtio devices
  or, with `--hardware`, emulated SATA, PS/2 and USB devices.
- **HP EliteBook 745 G6** (AMD Ryzen 5 PRO 3500U): the display and backlight, the GPU with Vulkan
  and video decoding, battery, Wi-Fi, Ethernet, audio, Bluetooth, the touchpad and suspend. Most
  of the hardware drivers were written for this machine.
- **Dell XPS 13 DX13260** (Intel Core 5 320): the panel with variable refresh, USB-C monitors with
  HDR, the GPU with Vulkan and video decoding, Wi-Fi, USB Ethernet, audio, the camera, Bluetooth, the
  touchpad and touchscreen, and processor power management.

Any other PC needs UEFI firmware, a processor with the x86-64-v3 instructions, and disk and input
devices the system has drivers for. Without a GPU driver, the desktop draws on the UEFI framebuffer.

## Design

DesktopOS is built for one person at a keyboard and mouse, and it favors low overhead, control, and
consistency. It is explicitly not a phone or server OS. Programs get a C library (mlibc), libc++
and enough POSIX to port real software. Below that layer:

- The microkernel provides threads, address spaces, memory, interrupts and a handful of
  kernel objects, reached through handles that carry rights. Drivers, file systems, networking
  and the compositor are user-space services that talk to each other with Cap'n Proto RPC over
  kernel channels. A device behind an IOMMU can reach only the memory allocated for it.
- There is no `fork` or `exec`. The Loader builds each process from scratch, so a child holds
  only what it was given. `posix_spawn` is built on that.
- There are no asynchronous signals. A program waits on a port for a child's exit, a timer,
  readiness, memory pressure or a request to terminate. A fault is a message on a channel. It
  goes to the process's own handler, a debugger or the Loader, which sees it with the process's
  other threads already stopped and hands it to the
  [crash reporter](services/crashreporter.md). `sigaction` for faults uses the same channel.
- A file is a pageset that a user-space file system fills on demand, so every file system shares
  the kernel's one page cache. Pipes, window buffers, shared memory and device buffers are the
  same kind of object.
- The kernel runs a virtual machine's processors and fills in its memory, and emulates no devices.
  A user-space service has those, so Linux's disk, network, windows and GPU are served by an
  ordinary program with only the permissions it was given.
- Memory is charged to the program that causes it to be used. The kernel objects a program
  creates, such as queued messages and handles, count against its own limit. A window's buffers
  are charged to the program drawing it, and GPU memory to the program that asked the driver for
  it, so the out-of-memory killer counts each where it belongs.
- The system is one read-only image identified by a digest of its contents (its seal), so the
  system that boots is exactly the one that was built. Your home directory, settings, fonts and
  applications live on a separate user volume, which replacing the system never touches. The
  same image boots from a USB stick, an internal SSD or the network, and an installed PC can pull
  a newer image from a web server in seconds.
- Every setting is described by a JSON Schema. The Settings window is generated from the schemas,
  a value a schema does not allow is refused, and running programs apply a change as soon as it
  is saved.
- Permissions belong to applications, as [Security](#security) describes.

## Security

The system has one user and no administrator account. What a program can reach depends on how it
was started and what its manifest declares. [security.md](security.md) has the threat model and
the rules in full.

- **Launching.** A program can never start another with more permissions than it has itself. The
  child gets its launcher's permissions, narrowed by its own manifest if it has one. `curl`, for
  example, declares little beyond network access, so a compromised `curl` can open no other
  service, regardless of who started it.
- **Applications.** Each application opens with its own identity. It sees its own data, what its
  manifest declares, and the files you pick for it in a file dialog the system draws.
- **Approval.** The first time you open an installed application, a review sheet asks for
  permissions including the internet, the local network, Wi-Fi, input devices, and folders.
  The sheet is shown on a trusted path that no other program can draw over, and the
  Privacy page in Settings can take back anything you approved. A program you build and run from a
  terminal has the terminal's permissions and needs no additional approval.
- **Sandboxes.** A terminal profile or the `sandbox` command runs programs with limits on the
  services they open, and the files and network locations they reach. A sandboxed program sees
  subtrees of the one file namespace at their real paths, and the rest is missing, so a path
  means the same thing in every process and every log.
- **Network.** A program reaches the internet and the local network only where it was granted
  each, and reaches other programs' servers on loopback only within its own sandbox. A manifest can
  name single hosts in place of the whole internet.
- **Remote Login.** Other computers can log in with SSH once you turn on Remote Login in Settings.
  Only the keys you add are accepted, each with a sandbox profile of its own, and only from the local
  network or a VPN ([services/ssh.md](services/ssh.md)).
- **VPN clients.** A VPN client is an installed application that the system starts and gives the
  packets routed to it. You approve it once and turn it on in Settings.
- **Linux.** Linux sees only the folders you share with it, and what it may reach is asked as for
  any application. An isolated machine has a disk of its own, and only the folders and hosts you
  allow it.
- **Caller identity.** A service that acts for its callers, such as the Logger or the compositor,
  takes the caller's identity from the connection the Loader set up, never from a message. A
  program cannot log as another or borrow its permissions by claiming to be it.
- **Executable memory.** Address-space reservations are handles with rights, so a region can be
  made that never holds executable code. Only a program whose manifest declares `jit` can make
  writable memory executable.
- **Boot partitions.** The EFI system partitions hold the loader, the kernel and the command
  line. The system's installer writes them. An application can only write there when the file has
  been chosen by the user in the trusted file dialog.
- **Keys and passwords.** A key agent holds your SSH, Wi-Fi, Bluetooth, and application keys and
  they are not visible outside the key agent, even within the terminal.
- **Encryption.** The user volume can be encrypted in place with AES-256-XTS. Your password
  unlocks it at boot, and is sealed to the machine's TPM where there is one
  ([services/lock.md](services/lock.md)).
- **Changed applications.** The system asks before opening an installed application whose files
  changed since it was last opened ([services/policy.md](services/policy.md#changed-applications)).

[hardening.md](hardening.md) describes what limits the reach of a memory-safety bug: the kernel
refusing user memory, stack canaries, bounds-checked containers, address randomization and guarded
allocation.

## Try it

Each [release](https://github.com/DesktopOS/DesktopOS/releases/latest) has an image for a virtual
machine on each architecture and one for a PC's USB stick. A release is named by the date it was
made, such as `2026.12.29`.

| To run it | Download | Needs |
|---|---|---|
| On a Mac with Apple silicon | `DesktopOS-<version>-aarch64.zip` | [UTM](https://mac.getutm.app) 5.0 or later, or QEMU 11.0 or later |
| On Linux on a PC | `DesktopOS-<version>-x86_64-vm.tar.xz` | QEMU and its UEFI firmware |
| On a PC itself | `DesktopOS-<version>-x86_64.img.xz` | A USB stick, UEFI firmware with Secure Boot off, and a processor with the x86-64-v3 instructions: an Intel Core from 2013's Haswell on, or any AMD Ryzen |

`SHA256SUMS` beside them holds each file's SHA-256, which this checks for the files you
downloaded:

```bash
shasum -a 256 -c SHA256SUMS --ignore-missing
```

A release's files cannot change once it is published, and GitHub signs what it published:
`gh release verify-asset -R DesktopOS/DesktopOS <version> <file>` checks a download against that.

The system is experimental, as the warning at the top says. A later release may not read the
volume an earlier one kept your files on, so keep nothing on it that you have nowhere else.

### On a Mac, in UTM

Unpack the zip and open `DesktopOS.utm`, which UTM adds to its list, then start it. The machine
has 4 GB of memory and a display of 2560 × 1600 pixels, which UTM shows at the Mac's own pixel
density; its settings in UTM change the memory and processors.

Beside it, `run.sh` boots the same machine in QEMU instead, for a Mac with `brew install qemu`,
with the system's console in the terminal. Run one or the other, not both at once: they share
their disks.

### On Linux, in QEMU

```bash
tar -xf DesktopOS-<version>-x86_64-vm.tar.xz
```

```bash
DesktopOS-<version>-x86_64-vm/run.sh
```

`run.sh` needs `qemu-system-x86_64` and the UEFI firmware for it, which a distribution packages
as OVMF (`ovmf` on Debian and Ubuntu, `edk2-ovmf` on Fedora and Arch). It uses KVM where
`/dev/kvm` is open to you, and prints the system's console in the terminal. The comments at its
top say what gives the machine a GPU, through the host's Vulkan driver, and how to ask for one or
refuse it; without one, the desktop is drawn on the CPU.

On a Mac the script takes the firmware from Homebrew's QEMU. On Apple silicon QEMU has to emulate
the processor, which is slow, so use the aarch64 machine there.

### On a PC, from a USB stick

Write the image to a USB stick of 1 GB or more with [balenaEtcher](https://etcher.balena.io) or
[Rufus](https://rufus.ie), which read the `.xz` file as it is, or on Linux with `dd`, where
`/dev/sdX` is the stick and everything on it is lost:

```bash
xz -dc DesktopOS-<version>-x86_64.img.xz | sudo dd of=/dev/sdX bs=4M conv=fsync
```

Turn Secure Boot off in the PC's firmware settings, and choose the stick from its boot menu. The
first boot grows the stick's user volume to the rest of the stick, and your files stay on it from
then on. [Where it runs](#where-it-runs) says which machines have drivers; on another, the
desktop may never appear. [Real hardware](#real-hardware) describes installing from the stick
onto the PC's own disk.

### Once it boots

The bar across the top has a button for each workspace, the launcher's icon, icons that open a
Terminal and Files, the current window's name, and the volume and clock. Windows are tiled. The
screen is divided into stacks, and each stack shows one of its windows with the others as tabs in
its title bar. A new window takes half the screen when one window is on it, and otherwise opens as
a tab in the focused stack. An application's windows go back where its last ones were.

| Keys | What they do |
|---|---|
| Super+Space, or the Copilot or Launchpad key | Open the launcher: applications, workspaces, settings and power, searched as you type |
| Super+Left, Right, Up or Down | Focus the stack on that side |
| Super+Page Down, Super+Page Up | Show the next or previous tab of the focused stack |
| Super+. | Float the focused window, or put it back in the layout |
| Ctrl+Left, Ctrl+Right | Show the workspace before or after |
| Super+1 to Super+9 | Show the specified workspace |
| Super+Shift+1 to Super+Shift+9 | Move window to the specified workspace |
| Super+X, C, V, A, Z or F | Cut, copy, paste, select all, undo or find |
| Super+W | Close the focused window's tab or document, or the window when it has neither |
| Super+Q | Close the focused window |
| Super+Alt+1, 2 or 3 | Save a picture of the screen, of the focused window or of a selection in `~/Screenshots` |
| Super, held alone | Show the keys that apply |

[services/windows.md](services/windows.md#layout-and-decorations) has the rest. Some things to try
in a Terminal:

- Change a setting and watch it apply. Window frames, the bar and application UI
  redraw in the new colors at once:

  ```
  Settings set system.appearance.scheme Graphite
  ```

  The same key is a control in the Settings window and a line in a JSON file under
  `/User/Settings` ([library/settings.md](library/settings.md)).
  `Settings set system.display.brightness 150` is refused, because the schema caps brightness at
  100, and `Settings reset system.appearance.scheme` puts the default colors back.
- Sandbox a command. Compare `ls /User/Home` with the same command under the `Agent` profile,
  which sees the system and one project folder. The rest of the home directory is missing from
  its listing:

  ```
  sandbox Agent ls /User/Home
  ```

  `sandbox` with no arguments lists the profiles, which are themselves a setting
  ([library/loader.md](library/loader.md#sandbox-profiles)).
- Use a window from the terminal. `tui` lists the open windows and applications, and shows the one
  you choose as text, with its buttons and fields ([apps/tui](apps/tui/README.md)).
- Use the network. A virtual machine reaches the internet through its host's networking, so
  `curl -I https://example.com` answers over TLS, and `ssh` and `python` are there too.

The About page in Settings says which release is running, as `uname -r` does.

### Installing more software

Chromium, Git, Doom and the other [ports](#more-software) are built for each release and kept on
the ports repository's [releases page](https://github.com/DesktopOS/DesktopOS-Ports/releases),
which lists them. One line in a Terminal installs one, here Doom:

```
curl -L https://github.com/DesktopOS/DesktopOS-Ports/releases/download/$(uname -r)/Doom-$(uname -r)-$(uname -m).tar.gz | tar -xz -C /User/Apps
```

The line asks for the bundle built for the running release, and a bundle runs on no other. An
application such as `Chromium` is in the launcher at once, and a command such as `git` runs by
name from the next prompt. Tailscale is turned on in Settings, on the VPN page.
[DesktopOS-Ports](https://github.com/DesktopOS/DesktopOS-Ports#releases) says what a release
holds.

### Updating a virtual machine

A virtual machine keeps the system on one disk and your files on another, so a later release can
replace the first and keep the second. Stop the machine, unpack the new release, and run its
`update.sh` with the folder of the machine to update, or for UTM, its `DesktopOS.utm` wherever
UTM keeps it:

```bash
DesktopOS-<version>-x86_64-vm/update.sh path/to/the/older/folder
```

A USB stick has no update yet: write the new image to it, which replaces what was on it.

## Build it

The system builds on macOS on Apple silicon (currently macOS 27 and Xcode 27, on Macs with 16 GB of
memory) and on x86_64 Linux (Ubuntu 26.10). On a Mac it needs Xcode and Homebrew. On another Linux
distribution, the packages may have other names. Either platform will build both arm64 and x86_64.

The first build takes a while, because it compiles its own LLVM, Rust and Go toolchains before it
compiles the system. Allow about 40 GB of disk for one architecture, half of it for the toolchain.
Building the toolchain needs the network: it downloads the Rust and Go sources and the compilers that
bootstrap them, each checked against a recorded SHA-256, and the crates the system's Rust code
uses from crates.io.

1. Install what the build uses. On a Mac, that is Xcode, [Homebrew](https://brew.sh) and these
   packages:

   ```bash
   brew install cmake ninja meson qemu mtools capnp ccache glslang llvm spirv-llvm-translator pkgconf nasm \
     python@3.15
   ```

   On Ubuntu:

   ```bash
   sudo apt install build-essential bison flex ccache clang lld cmake ninja-build pkgconf nasm \
     python3.15-dev python3.15-venv glslang-tools mtools llvm-22-dev libclang-22-dev \
     libclang-cpp22-dev libclc-22-dev libllvmspirvlib-22-dev spirv-tools-dev libssl-dev \
     libedit-dev libncurses-dev libxml2-dev zlib1g-dev \
     qemu-system-x86 qemu-system-arm qemu-system-gui qemu-system-modules-opengl qemu-utils ovmf \
     qemu-efi-aarch64
   ```

   The LLVM packages are used only to build the Intel GPU's Vulkan driver for the PC. The system
   itself is compiled by the toolchain from step 4. ccache is optional: with it, compiling again what
   was compiled before takes a fraction of the time ([building.md](building.md#the-compiler-cache)).

2. Get the source:

   ```bash
   git clone https://github.com/DesktopOS/DesktopOS.git
   ```

   ```bash
   cd DesktopOS
   ```

   ```bash
   tools/submodules.py
   ```

   The script fetches the submodules under `external/` at depth one, without their history (LLVM
   alone would otherwise be several gigabytes), and fetches only those nested submodules the build
   reads. Run it again after a pull that moves a submodule.

3. Create a Python environment for the build. It has to be Python 3.15, the version of the CPython
   submodule. Put it first on `PATH` so that build steps that run Python find it:

   ```bash
   python3.15 -m venv .venv
   ```

   ```bash
   .venv/bin/pip install pycapnp PyYAML Mako packaging
   ```

   ```bash
   export PATH=$PWD/.venv/bin:$PATH
   ```

   On Linux, have pip install `meson` and `ruff` too. The commit hook formats with both, and pip has
   the versions Homebrew does.

   Where pycapnp compiles against Homebrew's capnp when it installs, install it again after Homebrew
   upgrades capnp.

4. Build the toolchain: clang, lld and the LLVM binary tools from `external/llvm-project`, patched
   to add the `desktopos` target, then Rust and Go built against them
   ([toolchain/README.md](toolchain/README.md)). This is needed once, and again when a submodule
   the toolchain builds from, or one of its patches, changes. It also builds the capnp compiler from
   `external/capnproto` where `PATH` has none of that version, as on most Linux distributions.

   ```bash
   tools/toolchain.py build
   ```

5. Build the system and boot the desktop in a QEMU window, for the processor the build machine has:
   `aarch64` on Apple silicon, or `x86_64` on a Linux PC.

   ```bash
   tools/run.py production x86_64
   ```

   That one runs on the machine's own processor, through the Hypervisor framework on a Mac and KVM
   on Linux, where `/dev/kvm` has to be open to you. QEMU emulates the other, which is slower. With
   no display, as over ssh, `tools/run.py` serves the window over VNC on the loopback interface and
   prints how to reach it.

### Testing and measuring

The test suite runs inside the OS. This command builds the test media, boots them with no window,
prints the debug console, and exits non-zero if a test fails or the kernel panics:

```bash
tools/run.py test x86_64 --headless
```

Name the architecture of the build machine's processor here too, which is several times faster to
test. `tools/run.py --help` lists the other options, such as `--hardware`, `--audio`, `--usb-image`,
`--fresh` and `--trace`, which reports where the time went ([library/trace.md](library/trace.md)).
[tools/drive.py](tools/drive.py) boots the desktop with no window and drives it from JSON steps
that wait for the console, type, click, resize the display and take screenshots. The screenshots on
this page were taken with it. [building.md](building.md) describes the build directories
and the two modes.

Some checks need more, and are skipped or refused without it: `samba` for the suite's SMB checks,
`swtpm` for `--tpm`, and OpenSSL's `openssl` for the encrypted volumes that `tools/drive.py --encrypt`
makes. Homebrew and Ubuntu use those names, and Ubuntu's `smbclient` and `swtpm-tools` are needed
too. Ubuntu starts a Samba server when it installs one, which the checks do not use:

```bash
sudo systemctl disable --now smbd nmbd
```

### Real hardware

[Where it runs](#where-it-runs) says what a PC needs and which machines have drivers.
[tools/deploy.py](tools/deploy.py) writes a build to a USB stick on macOS, and can refresh a stick
without rewriting all of it. `tools/deploy.py --help` lists its actions.

```bash
tools/deploy.py write production --disk /dev/disk4
```

[kernel/boot.md](kernel/boot.md#network-boot) covers booting a PC over the network, which also
needs `dnsmasq` (`dnsmasq-base` on Ubuntu, which does not start a server).

To install on a PC's internal SSD, boot it from the stick or the network, and open Setup from the
launcher. Its Install page says what the disk lacks, and **Prepare Disk…** makes it: an EFI system
partition, two partitions for the system and a user volume, which holds your files. **Install** then
copies the running system onto the disk and has the PC's firmware start it first
([apps/setup](apps/setup/README.md)).

These programs do the same from a command line. They need disk access that a shell cannot give, so
run them from the launcher's Run row:

- `partition` makes the partitions the others fill. `partition list` shows the disks, their
  partitions and the free space between them, and `partition prepare block/0` makes those an
  install needs ([services/storage.md](services/storage.md#partitioning-a-disk)).
- `mkdesktopfs` formats a partition as an empty desktopfs volume, optionally encrypted, to be the
  user volume that holds your files. `mkdesktopfs --list` shows the partitions, and
  `mkdesktopfs --user --label alex volume/5` formats one as a user volume, which the system finds by
  itself, labeled with the [user name](services/storage.md#the-user-name) it gives, and prints its
  identity, which the system's command line can name with `user=`
  ([services/storage.md](services/storage.md#a-persistent-user-volume)). With several, the lock
  screen asks which to start with at each boot. `mkfat` formats one as FAT32, as a disk with no EFI
  system partition yet needs: `partition create block/0 --type efi --size 512M` makes it.
- `sysinstall` copies the running build onto the disk: the system volume into a partition set
  aside for it, and the loader, the kernel and the command line onto the EFI system partition. It
  then has the PC's firmware start the installed system first.
  Its `--command-line` option sets the installed system's command line, which is where `user=`
  goes. Later, `sysinstall --from URL` installs a newer build from a web server, and
  `sysinstall --update` fetches from the same place again. The build an install replaces is kept
  to fall back to ([kernel/boot.md](kernel/boot.md#installing-to-a-disk)).

`partition` moves and shortens nothing, so make room on a disk another system fills with that
system's own tools first. [kernel/boot.md](kernel/boot.md#installing-to-a-disk) describes what the
disk needs.

## Documentation

Documentation lives next to the code it describes. Good places to start:

- [security.md](security.md): the security model
- [hardening.md](hardening.md): exploit mitigations in the kernel and programs
- [kernel/boot.md](kernel/boot.md): how each machine boots, and the volumes it mounts
- [drivers/README.md](drivers/README.md): how drivers are found, started and given access
- [library/loader.md](library/loader.md): starting programs, dynamic linking and declared use
- [services/storage.md](services/storage.md): desktopfs and the system and user volumes
- [services/windows.md](services/windows.md): the compositor, the window layout and input
- [services/network.md](services/network.md): the network service, tunnels and what programs reach
- [services/ssh.md](services/ssh.md): logging in from another computer
- [services/vms.md](services/vms.md): running Linux, and [kernel/guests.md](kernel/guests.md): the
  kernel's part of a virtual machine
- [library/ui.md](library/ui.md): the UI framework, and [library/ui/style.md](library/ui/style.md)
  for the visual style
- [library/settings.md](library/settings.md): settings domains, their schemas and their files
- [library/sdk.md](library/sdk.md): building programs outside the tree
- [apps/testsuite/README.md](apps/testsuite/README.md): the system tests
- [fuzzing.md](fuzzing.md): randomized testing, and desktopfs's crash points
- [library/trace.md](library/trace.md): measuring where time goes
- [building.md](building.md): the build directories, the two modes and what the test mode checks

[AGENTS.md](AGENTS.md) has the conventions for working in the tree, for people and coding agents
alike.

## Contributing

Pull requests are welcome, though I am not actively looking for contributors.
[CONTRIBUTING.md](CONTRIBUTING.md) says what to expect and how to send a change or report a bug.
Run `tools/setup-hooks.sh` once to format staged files on every commit and check each push for
private keys and access tokens ([tools/pushcheck.py](tools/pushcheck.py)). The formatting uses
the toolchain's clang-format, meson's own formatter, and `ruff` for Python, from Homebrew or pip.

## License

DesktopOS is released under the [MIT License](LICENSE).

The software in `external/` is under its own licenses. That covers the submodules and the files
copied from Chromium ([external/chromium](external/chromium/README.md)) and OpenBSD
([external/openbsd](external/openbsd/README.md)). The files in `ports/` and `toolchain/` that
build that software into the system are DesktopOS's own, with two exceptions: patches to other
projects' code are under the license of the code they change, and `ports/openssl/cacert.pem` is
Mozilla's certificate list, under the MPL 2.0. Files elsewhere that carry another copyright
notice, such as the parts of the AMD and Intel GPU drivers taken from Linux, keep their own
license too. The fonts in [fonts/](fonts/README.md) are under the SIL Open Font License, and the
device firmware in [firmware/](firmware/README.md) may be redistributed only unmodified, under
the license beside it. [licenses.md](licenses.md) describes the notices a system image carries
for the code built into it.

As the FreeType License requires: portions of this software are copyright © 2026 The FreeType
Project (www.freetype.org). All rights reserved. As libjpeg-turbo's license requires: this
software is based in part on the work of the Independent JPEG Group.
