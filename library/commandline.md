# The boot command line

`user-include/base/log.h` says what a log level is for: it lets somebody who is not the author
decide, later and without rebuilding, how much of what a program has to say they want to hear. The
trace mask in `library/trace.md` wants exactly the same thing for the same reason. Both need
somewhere to be said at the moment of booting, or the answer lives in a file inside the boot archive
and changing it means rebuilding an image.

This is that place: a line of words the boot loader hands the kernel, which the kernel carries and
user space reads.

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

## The words

The Loader reads the line, because it is the one program that cannot be told anything through its
environment -- the kernel starts it and hands it none -- and because everything else in the system
is something it started. What it recognises it applies to itself and puts in every child's
environment, which is how one word on one line reaches every process.

| | | |
|---|---|---|
| `log=<specification>` | `DESKTOP_LOG` | A default level, then any number of `tag=level` overrides, separated by commas: `log=debug`, `log=error,Vfs=trace`. |
| `trace=<categories>` | `DESKTOP_TRACE` | Category names separated by commas, or `all`. `library/trace.md` lists them. |
| `compress=<on\|off>` | -- | Whether the machine compresses anonymous memory when it runs short. Absent leaves the kernel's answer, which is on. `kernel/memory/compression.md`. |

**The line wins over the file.** `Boot.json` and `Log.json` are what this install does every time,
and the line is what somebody asked for this once. An empty value is an answer rather than an
absence: `trace=` turns off an install that traces.

**A word the Loader does not recognise is passed over.** So is a word that is not `key=value` at
all. The line is where a person types, and a machine that would not boot over a misspelling is the
wrong answer to a misspelling -- and the wrong answer, too, to a key some later part of the system
claims for itself.

**`log=` reaches three places from one word.** The Logger's filter applies it over `Log.json`; the
base library's fallback threshold reads the same variable, so a line that never reaches the Logger
is kept on the same terms; and the Loader sets its own before it says anything, because it is the
program that starts the Logger and everything it says takes the fallback. The syntax has one parser,
`logWalkSpecification` in `<base/log.h>`, because a syntax with two parsers is a syntax with two
dialects.

**`trace=` reaches the kernel too.** The Loader passes what it resolved to `traceControl`, which is
where the records no program can produce are turned on. "Trace scheduling" should not mean asking two
things in two places.

## Setting it

```
tools/run.py test x86_64 --headless --command-line "log=debug"
tools/run.py test x86_64 --headless --trace=loader,rpc
```

`--trace` and `--compress` are second spellings of one word each: they append `trace=` and
`compress=` to whatever `--command-line` said, after it, so the two together are the more specific
request rather than a contradiction.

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

**A key the kernel reads.** Every word on the line is user space's, including the ones the kernel
acts on: the trace mask and the compression switch both reach it from the Loader, for the reason
above. The cost is that the kernel's records do not start, and its compression does not stop, until
the Loader runs -- which for the records was already true, and for compression is a few milliseconds
before anything has allocated enough to be worth compressing.

`compress=` differs from the other two in one way and it is worth saying why: it changes what the
machine does rather than what it reports, so the call behind it is gated on a right the Loader has
and passes to nothing. A word on this line is not authority.

**A way to change it while the machine is running.** This is a decision made once per boot. The
Logger's `setLevel` is the run-time half for log levels and there is no equivalent for the trace
mask; `library/trace.md` says why a service for it is not worth what it costs.

**A syntax the kernel enforces.** `setCommandLine` takes bytes. What a word means is settled where
it is read.
