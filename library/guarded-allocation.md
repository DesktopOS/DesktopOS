# Guarded allocation

Every dynamically linked program takes a small sample of its allocations from memory where a use
after free or an overflow faults at the instruction that did it, and is told what happened. It
is [GWP-ASan](https://llvm.org/docs/GwpAsan.html), from compiler-rt in `external/llvm-project`,
in front of mimalloc in [the C library](README.md#the-c-library), and it runs in production builds
as much as in test ones, as assertions do ([library/base/mlibc/allocator.cpp](base/mlibc/allocator.cpp)
and [guarded.cpp](base/mlibc/guarded.cpp)).

## How it samples

One allocation in about 5000, chosen per thread at random, is given a page of its own between
pages nothing is mapped at, in a reservation labeled `guarded-heap`. It is placed so that one end
of the block is against the inaccessible page: a run off the end, or off the start, faults. When it
is freed its memory stops existing, so any later access faults. An allocation too large for a page,
or made while all 16 slots are in use, comes from the regular heap instead.

The allocator records where each sampled allocation was made and freed, which is what makes a
report useful: the fault says where the bad access was, and the record says where the memory came
from. Only dynamically linked programs sample: the Loader, the one static program, is what would
give its crash to the crash reporter.

`GWP_ASAN_OPTIONS` in a program's environment changes this for that program, in GWP-ASan's own form:
`GWP_ASAN_OPTIONS=SampleRate=100:MaxSimultaneousAllocations=64`, and `Enabled=0` turns it off. Only
those three are read; the C library's number parsing is not usable yet at startup.

## Reports

A guarded access is a page fault, and the kernel handles it like any other: the process gets it,
and with nothing to handle it the Loader gives it to the [crash reporter](../services/crashreporter.md).

The reservation's first page is a [`GuardedHeapHeader`](../common-include/base/guardedheap.h), where
the crash reporter finds the allocator's state and its record of each slot, in the crashed
process's memory. It reads them the way it reads a stack, through a handle that can only read, and
compiler-rt's own crash handler (`crash_handler.cpp`) works out what happened from them. The report
leads with what was found:

```
Shell (process 88) crashed with a use after free of a 64 byte allocation at 0xe2e5f4dbfc0, ...
  allocated by thread 90:
    #0 ... in Shell+0x123 CreateThing()+0x14
  freed by thread 90:
    #0 ... in Shell+0x456 DropThing()+0x28
  thread 90, which raised it:
    #0 ... in Shell+0x789 UseThing()+0x38
```

The summary's `description` says the same, and the text report has it all
([the log](../services/crashreporter.md#the-log)). A double free, which faults in the allocator
rather than in the program, is reported the same way.

## What it costs

Sampling costs a thread-local counter on every allocation and one address comparison on every free.
A sampled allocation costs the system calls that make its page exist and go away again, which is
why one in 5000 rather than one in fifty.

Measured on 2026-11-09, on the aarch64 test build under HVF with no other work running, in a loop
of 32 pairs of `malloc(48)` and `free`, run as `GWP_ASAN_OPTIONS=SampleRate=<n>`:

| Sampling | Time per pair |
| --- | --- |
| `Enabled=0` | 7.3–7.5 ns |
| default, 1 in 5000 | 7.0–7.1 ns |
| 1 in 500 | 10.3 ns |

So the default rate is within the noise, while the rate shows up as expected at ten times the
sampling. That benchmark is the most malloc-bound code there can be; ordinary programs spend far
less of their time allocating. Each process also has a few pages of memory set aside, one of which
is touched at startup (the header); the slot metadata is touched when something is sampled.

A slot held by a long-lived allocation stays held, so a process that fills all 16 samples nothing
more until one is freed.

## Test

The `guarded heap` test runs a child that allocates, frees and writes the freed memory, with
`SampleRate=1` so the allocation is sampled, and checks the crash reporter says it was a use after
free and where the memory was allocated and freed.
