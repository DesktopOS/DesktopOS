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
`production-system` are one mode's boot disk and volumes. The PC's other boot media are
`<mode>-usb` (`Desktop.usb`, which `tools/deploy.py` writes), `<mode>-ramdisk` (`RamDisk.disk`)
and `<mode>-netboot` (`Netboot/`, which `tools/netboot.py` and `tools/publish.py` serve). The
tools build through these targets while holding the directory's build lock
([tools/buildlock.py](tools/buildlock.py)); a plain `ninja` does not wait for it.

What is in `out/` is a copy, made by [tools/stage.py](tools/stage.py) on every build, which costs
nothing on APFS. A file only the build writes, such as `Desktop.img`, is copied again whenever
the build's or the copy changed: `tools/run.py` writes each run's kernel command line into the
copy of the boot disk. A volume the machine writes, `Data.img`, `UsbTest.img` and the PC's
`Uefi-vars.fd`, is kept across runs and replaced only when the build makes a new one, which
discards what earlier runs wrote; `tools/run.py --fresh` replaces `Data.img` sooner, and a test
run always starts with a new `UsbTest.img`. The next build stages a removed `out/<arch>/<mode>`
again. The SDK is written straight into `out/<arch>/sdk`, so after removing it, the next
`tools/run.py` run, or deleting `build/<arch>/sdk.stamp`, has the build write it again.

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
