# Building

[README.md](README.md#try-it) lists what the build needs and the commands that build and boot the
system. This describes where the build keeps its work, how its two modes differ, and what the
test mode checks at run time. [toolchain/README.md](toolchain/README.md) covers the compiler, and
[library/sdk.md](library/sdk.md) building programs outside the tree.

## The build directories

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
`production-system` are one mode's boot disk and volumes. `<mode>-disk` is the two disks a
virtual machine is given, which `tools/run.py --disk` boots: `System.disk`, holding the boot
partition and the system volume, and `User.disk`, holding the data volume alone. The
PC's other boot media are `<mode>-usb` (`Desktop.usb`, which `tools/deploy.py` writes),
`<mode>-ramdisk` (`RamDisk.disk`) and `<mode>-netboot` (`Netboot/`, which `tools/netboot.py` and
`tools/publish.py` serve). The
tools build through these targets while holding the directory's build lock
([tools/buildlock.py](tools/buildlock.py)); a plain `ninja` does not wait for it.

What is in `out/` is a copy, made by [tools/stage.py](tools/stage.py) on every build, which costs
nothing on APFS. A file only the build writes, such as `Desktop.img`, is copied again whenever
the build's or the copy changed: `tools/run.py` writes each run's kernel command line into the
copy of the boot disk. A volume the machine writes, `Data.img`, `User.disk`, `UsbTest.img` and
the PC's `Uefi-vars.fd`, is kept across runs and replaced only when the build makes a new one,
which discards what earlier runs wrote; `tools/run.py --fresh` replaces `Data.img` and
`User.disk` sooner, and a test run always starts with a new `UsbTest.img`. `System.disk` is a
copy of the first kind, so a change to the system replaces it and keeps `User.disk`, as a release
replaces a virtual machine's system disk. The next build stages a removed `out/<arch>/<mode>`
again. The SDK is written straight into `out/<arch>/sdk`, so after removing it, the next
`tools/run.py` run, or deleting `build/<arch>/sdk.stamp`, has the build write it again.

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

## Releases

[tools/release.py](tools/release.py) builds both architectures' production media from a clean
checkout at a tag and packages them in `out/release/<tag>`:

- `DesktopOS-<tag>-x86_64.img.xz`, the PC's boot stick, to write to a USB stick.
- `DesktopOS-<tag>-x86_64-vm.tar.xz`, the same disk as a qcow2 image, and a script that boots it
  in QEMU with virtio devices.
- `DesktopOS-<tag>-aarch64.zip`, a virtual machine for UTM on an Apple silicon Mac, written by
  [tools/utm_bundle.py](tools/utm_bundle.py), and a script that boots its files in QEMU on the
  virt board.
- `SHA256SUMS`.

Each disk's data volume takes the rest of its disk at its first boot
([A first boot](services/storage.md#a-first-boot)). The script takes the media from
`build/<arch>`, since runs write to the data volume in `out/`, and publishes nothing: it prints
the commands that would. `--trial` packages a commit without a tag. Its docstring says what each
QEMU script needs of its host.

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
