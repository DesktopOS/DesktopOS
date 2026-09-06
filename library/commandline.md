# The boot command line

`user-include/base/log.h` says what a log level is for: it lets somebody who is not the author
decide, later and without rebuilding, how much of what a program has to say they want to hear. The
trace mask in `library/trace.md` wants exactly the same thing for the same reason. Neither could
have it, because there was nowhere to say it at the moment of booting -- both were read out of a
file inside the boot archive, so changing one meant rebuilding an image.

This is that place.

```
  grub.cfg: multiboot2 /Desktop/System/Kernel log=debug     qemu -append "log=debug"
        │                                                              │
        ▼                                                              ▼
  a Multiboot2 command line tag                          /chosen/bootargs in the devicetree
        │                                                              │
        └────────────────► setCommandLine ◄────────────────────────────┘
                                 │
                                 ▼
                          systemCommandLine
```

## The kernel carries it and does not read it

`kernel/kernel/commandline.cpp` is a buffer and two functions. Machine startup copies the line into
it and nothing in the kernel ever looks at what the words say -- the words are given their meaning
in user space, by whoever the key belongs to.

**Copied, into .bss.** Both machines hand it over inside memory that is about to stop being
reachable: the PC's is in the Multiboot2 structure, which is unmapped once the modules have been
read, and the virt board's is in the devicetree blob, which is only reachable through the block
descriptors `start.S` came up on. Both are read before there is an allocator, so the buffer is a
fixed 512 bytes and a longer line keeps as much of itself as fits. A truncated line is more use to
whoever typed it than none at all.

**Copied early.** On both machines this is the first thing read out of the firmware handoff, before
the memory map, because it is what says how much of the rest of boot is worth hearing about.

## Reaching it

```c++
SystemCall SystemCallError systemCommandLine(char *buffer, size_t capacity, size_t *length);
```

`length` always answers how long the line is; `capacity` may be zero, which is how a caller asks
only for that before sizing a buffer. What is written is always terminated, so a caller that asked
for less than there is gets a shorter string rather than an unterminated one and learns from
`length` that it saw only part.

There is no shared constant for the longest line, deliberately. How much room the kernel keeps is
the kernel's business, and a caller that reads the length has no need to know it.

Unprivileged, on the argument `debugWrite` and `systemMemoryInfo` are unprivileged by: what this
machine was booted with is not a secret from the programs running on it.

## Setting it

```
tools/run.py test x86_64 --headless --command-line "log=debug"
```

Neither machine needs a rebuild for it and neither carries it the same way.

**The virt board takes it from QEMU.** `-append` is written into `/chosen/bootargs` in the
devicetree QEMU builds, which is the same node `-initrd` is recorded in and is already being read.
A Raspberry Pi arrives at the same property from `cmdline.txt`, so the board port needs nothing of
its own.

**The PC has no such channel.** Its command line is what GRUB puts after the kernel's path in
`grub.cfg`, and that file lives on the FAT partition of the boot disk. So `run.py` rewrites it
inside the image the build just produced, with `mcopy` -- the same `mtools` the image was made with.
That is a few milliseconds and no compilation, which is what makes the line a property of the run
rather than of the build.

**It is written on every run, the empty line included.** Nothing in the build knows the image was
touched, so a line left behind by an earlier run would boot again with nothing saying so, and the
first symptom of a run that is quietly still tracing is a test that times out.

## What is not here

**A key the kernel reads.** Every word on the line is user space's. The kernel's own trace mask
answers to `traceControl`, which the Loader calls with what it resolved -- "trace scheduling" should
not mean asking two things in two places, and that argument does not stop being true because the
answer now arrives on a command line. The cost is that the kernel's records do not start until the
Loader runs, which was already true.

**A syntax the kernel enforces.** `setCommandLine` takes bytes. What a word means is settled where
it is read.
