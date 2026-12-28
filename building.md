# Building

[README.md](README.md#build-it) lists what the build needs and the commands that build and boot the
system. This describes where the build keeps its work, how its two modes differ, and what the
test mode checks at run time. [toolchain/README.md](toolchain/README.md) covers the compiler, and
[library/sdk.md](library/sdk.md) building programs outside the tree.

## The build directories

```
build/<arch>/          the Meson build of one architecture, for both modes
build/toolchain/       the toolchain; see toolchain/README.md
build/ccache/          compiled objects to reuse; see The compiler cache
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
`production-system` are one mode's boot disk and volumes. `<mode>-disk` is the two disks a
virtual machine is given, which `tools/run.py --disk` boots: `System.disk`, holding the boot
partition and the system volume, and `User.disk`, holding the data volume alone. The
PC's other boot media are `<mode>-usb` (`Desktop.usb`, which `tools/deploy.py` writes),
`<mode>-ramdisk` (`RamDisk.disk`) and `<mode>-netboot` (`Netboot/`, which `tools/netboot.py` and
`tools/publish.py` serve). The
tools build through these targets while holding the directory's build lock
([tools/buildlock.py](tools/buildlock.py)); a plain `ninja` does not wait for it.

What is in `out/` is a copy, made by [tools/stage.py](tools/stage.py) on every build, which shares
its blocks with the original on a file system that can, such as APFS, Btrfs or XFS, and elsewhere
leaves out the holes. A file only the build writes, such as `Desktop.img`, is copied again whenever
the build's or the copy changed: `tools/run.py` writes each run's kernel command line into the
copy of the boot disk. A volume the machine writes, `Data.img`, `User.disk`, `UsbTest.img` and
the PC's `Uefi-vars.fd`, is kept across runs and replaced only when the build makes a new one,
which discards what earlier runs wrote; `tools/run.py --fresh` replaces `Data.img` and
`User.disk` sooner, and a test run always starts with a new `UsbTest.img`. `System.disk` is a
copy of the first kind, so a change to the system replaces it and keeps `User.disk`, as a release
replaces a virtual machine's system disk. The next build stages a removed `out/<arch>/<mode>`
again. The SDK is written straight into `out/<arch>/sdk`, so after removing it, the next
`tools/run.py` run, or deleting `build/<arch>/sdk.stamp`, has the build write it again.

## The compiler cache

Where [ccache](https://ccache.dev) is installed, every C and C++ compile goes through it, and an
object compiled once from the same source, headers and flags is copied out of `build/ccache`
instead of compiled again: in a build directory made again from nothing, after moving between
commits, or in the toolchain's build. One cache serves both architectures and outlives the build
directories. [tools/compilercache.py](tools/compilercache.py) puts ccache in front of:

- what Meson compiles, in two machine files it writes to `build/` for `tools/run.py` to set a build
  directory up with, so a plain `ninja` uses the cache too. A build directory keeps the way it was
  set up, so one made before ccache was installed uses it once it is removed and made again;
- LLVM and the rest of the toolchain, in a build directory CMake has not configured yet;
- Mesa, and what the tree builds against its own SDK, whose driver runs the launcher
  `DESKTOP_COMPILER_LAUNCHER` names ([library/sdk.md](library/sdk.md#the-compiler-driver)).

It does not cover Rust, Go, links, or the code ThinLTO generates as it links. The cache holds at
most a twentieth of the disk, from 20 GB to 100, unless `build/ccache/ccache.conf` is changed to say
otherwise, and drops what was used longest ago.
`ccache -d build/ccache -s` shows how much of the last builds came from it. Nothing but time is lost
by removing it.

## File names

No file name the build compiles into an object names a directory of the machine that built it,
so an image says nothing about where it was built and is the same from any checkout. Files are
named relative to the repository:

- `__FILE__`, which assertions and panics print: `library/base/memory.cpp`. The kernel names
  its own files from `kernel/` and the runtime libraries' as `libcxx/...`
  ([kernel/meson.build](kernel/meson.build)).
- Debug data: each compile records the build directory relative to the repository
  (`build/<arch>`) and its sources relative to that. lldb and `llvm-symbolizer` run from the
  repository find the sources; [tools/lldb.py](tools/lldb.py) runs lldb there, and
  [tools/faults.py](tools/faults.py) reads the names against it.

[meson.build](meson.build)'s `file_prefix_flags` do this for everything Meson compiles, and
[tools/mesa-port.py](tools/mesa-port.py) the same for Mesa. What the tree builds against the SDK,
such as Intel's media driver and lldb-server, names the repository as its source root, which
`desktop-cc` and `desktop-cargo` name files relative to; the SDK's own files are `/sdk/...`
([library/sdk.md](library/sdk.md#file-names)). Rust's standard library names its files
`/rustc/<commit>/...` ([toolchain/README.md](toolchain/README.md#rust)).

## The system volume's dates

Everything on the system volume, `/Desktop` on a running system, is dated by the latest commit of
the checkout, changes not committed included. Each build asks git for the date, and a commit has the
next build write both modes' `Desktop.img` again, with a new seal, and the boot media that hold the
seal, even when it changes nothing else built. A tree with no git history dates them 2000-01-01, as
the build does the files on the boot disk and on a new data volume.

A file's date therefore says which build it came with, not when it last changed. What has to know
whether a program on `/Desktop` changed compares its contents or its build ID.

## Releases

A release is named by the UTC date it is cut, `2026.12.07`, and a later one cut the same day by a
count after it, `2026.12.07.1`, so text sorts the names in the order of the releases. Nothing
else has a version: no interface is kept compatible from one release to the next, so the SDK and
the ports built against it belong to the release they were made from.

[version.txt](version.txt) holds the version of the tree, which
[tools/version.py](tools/version.py) reads and checks. The commit a release is made from names
the release there, and the commit after it adds `+dev`, which stays until the next release:
`2026.12.07+dev` is the tree after that release, and `0+dev` the tree before the first. The build
compiles in what the file says and nothing of the checkout's history, so a commit alone compiles
nothing again; it does [date the system volume](#the-system-volumes-dates). The version is what the
kernel prints as it starts,
what `uname -r` and `/etc/os-release` give a program, and what Settings' About page
([apps/settings/README.md](apps/settings/README.md#about)), `sysinstall --list`, a crash report
and the SDK's description say. It names a release, not a build: the system volume's seal names a
build exactly, and the About page shows both.

[tools/release.py](tools/release.py) builds both architectures' production media from a clean
checkout whose `version.txt` names a release, and packages them in `out/release/<version>`:

- `DesktopOS-<version>-x86_64.img.xz`, the PC's boot stick, to write to a USB stick.
- `DesktopOS-<version>-x86_64-vm.tar.xz`, a virtual machine's two disks as qcow2 images, and a
  script that boots them in QEMU with virtio devices.
- `DesktopOS-<version>-aarch64.zip`, a virtual machine for UTM on an Apple silicon Mac, written
  by [tools/utm_bundle.py](tools/utm_bundle.py), and a script that boots its files in QEMU on the
  virt board.
- `SHA256SUMS`.

Each disk's data volume takes the rest of its disk at its first boot
([A first boot](services/storage.md#a-first-boot)). The script takes the media from
`build/<arch>`, since runs write to the data volume in `out/`, and publishes nothing: it prints
the commands that tag the commit, make a draft of the release on GitHub and publish it. The tag
comes last, once the packaged files have been tried, so the files tried are the files published;
a published release's files and tag cannot change. `--trial` packages any commit, named by its
hash. The script's docstring says what each QEMU script needs of its host.

A release also exports each architecture's SDK again, so that its description names the release
and its commit for the ports built against it, which `ports.py release` in the ports checkout
packages as a release of their own
([DesktopOS-Ports](https://github.com/DesktopOS/DesktopOS-Ports#releases)). It keeps the debug
data the build split from every program and library in `out/release/<version>/symbols`, which is
not published: it names the frames of a crash reported from the release, and later builds replace
it in `build/<arch>`.

Before packaging, [tools/releasecheck.py](tools/releasecheck.py) reads every file on the media,
the volumes' files decompressed, for what [tools/pushcheck.py](tools/pushcheck.py) refuses in a
push and for names of the machine that built them: the checkout's directory, the home directory,
the host's names and the like. It runs on its own over any image or directory.

## Undefined behavior checks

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
