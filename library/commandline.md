# Boot command line

The boot loader passes a command line to the kernel, which stores it for user-space
configuration. The Loader interprets `log=` and `trace=` and propagates them to
child environments.

| Boot option | Environment | Meaning |
|---|---|---|
| `log=info,Vfs=debug` | `DESKTOP_LOG` | Default level and comma-separated `tag=level` overrides |
| `trace=loader,rpc` | `DESKTOP_TRACE` | Comma-separated trace categories, or `all` |
| `smp=1` | none | How many processors to start. Absent starts every one the firmware describes |
| `heartbeat=2` | none | Seconds between a line from the bootstrap processor's timer. Absent means none |

`smp=` and `heartbeat=` are the exceptions to the rule below: the kernel reads
them itself, through `commandLineNumber`, because both are decided long before
there is a program to ask. It is a bring-up tool -- a fault that goes away at
`smp=1` has something to do with running on more than one processor, and one that
does not has nothing to do with them -- and nothing propagates it to user space.
A program that wants the number asks `systemProcessorInfo`, which answers what was
actually started.

`heartbeat=` is the other one. Timers are processed on the bootstrap processor and
nowhere else, so a machine that stops printing this has stopped running timers for
every program on it, while one that keeps printing it while a program waits forever
has a fault that is not the clock. Each line carries the interrupted instruction
pointer, which says what that processor was doing. It is a bring-up tool: leave it
off unless a machine is not finishing its boot.

Command-line values override boot configuration. An empty `trace=` disables
configured tracing. Unknown keys and words without `=` are ignored. The shared
`logWalkSpecification` parser keeps Logger and fallback log filtering consistent.
The Loader also applies trace settings to the kernel through `traceControl`.

## Passing options

```sh
tools/run.py test x86_64 --headless --command-line "log=debug"
tools/run.py test aarch64 --headless --trace=loader,rpc
```

`--trace` appends a `trace=` option after the supplied command line. On QEMU virt,
`-append` becomes `/chosen/bootargs` in the devicetree. On the PC, the runner uses
`mcopy` to write `/Desktop/System/CommandLine.txt` into the boot image after
building it, which is where the EFI loader reads it. It writes the file on every
run, including an empty command line, so options from a previous run do not
persist. Changing these options requires no recompilation.

## Kernel interface

[commandline.cpp](../kernel/kernel/commandline.cpp) copies the firmware string into
a fixed 512-byte buffer before its source memory becomes unavailable. Longer
strings are truncated. The kernel stores the text without parsing the options.

`systemCommandLine(buffer, capacity, length)` is unprivileged. It reports the full
stored length and copies a NUL-terminated string when capacity is nonzero. Callers
can query the length with zero capacity and need not depend on the kernel's limit.
See [system.h](../common-include/base/system/system.h) for the declaration.

[trace.md](trace.md) lists trace categories. [output.md](../services/output.md)
describes Logger configuration and the debug-port fallback.
