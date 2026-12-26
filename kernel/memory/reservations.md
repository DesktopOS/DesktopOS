# Address space reservations

A reservation is a range of a process's address space held through a handle, and everything in a
process but the Loader's own image is mapped in one.
[vmar.h](../../common-include/base/system/vmar.h) describes the calls. This page is what they
promise a program that reserves far more than it uses, as a JavaScript engine does: V8's sandbox is
one reservation of 1,376 GB, small pieces of which are committed, decommitted and protected for as
long as the program runs.

Reserving costs no pages, and neither does allocating inaccessible memory. Committing cannot fail:
the kernel overcommits, and a page that cannot be produced when it is touched leads to
[reclaim](memory.md#reclamation) and then to ending a process. The [page
limit](memory.md#per-process-limits) counts pages rather than addresses, so a program that reserves
a terabyte can still be capped.

## Ceilings

Every mapping has a ceiling fixed when it is made (`maximumProtection`), which `vmarProtect` cannot
exceed. An allocation needs the handle rights for its ceiling's reading and writing, so a handle
with only `kAlloc` can make guards and nothing else. Execute is outside an anonymous ceiling, and is
decided by the handle `vmarProtect` is called through. A `kNoAccess` ceiling is a guard that can
never be opened.

The C library's anonymous `mmap` asks for a read/write ceiling whatever protection it starts with,
so `mmap(PROT_NONE)` followed by `mprotect` reserves memory and commits it, as POSIX allows.

## Discarding and replacing

| POSIX | Call | Leaves |
|---|---|---|
| `madvise(MADV_DONTNEED)` | `vmarDecommit` | The mapping and its protection; the next touch reads zero, or the pageset's page |
| `madvise(MADV_FREE)` | `vmarLazyFree` | The same, for anonymous memory alone, with the pages kept [until memory runs short](memory.md#lazily-freed-memory) |
| `mmap(MAP_FIXED)` | `vmarAlloc` with `kVmarReplace` | New anonymous memory, in one step, so no other thread can take the addresses between |
| `mmap` with a hint | `vmarAlloc` with `kVmarExclusive` | What was there; the call is refused if anything was |

These act on the C library's own reservation, the heap, which is 1 TB, and on any reservation a
program [lends it](../../library/README.md#the-c-library). A program that needs more than the heap
holds, or its own rights or label on a range, reserves its own, as V8 does.

## What an operation costs

- **Pages mapped, not the size of the range.** Releasing, decommitting and protecting walk the page
  tables with `walkUserRange` ([user_walk.h](../include/kernel/user_walk.h)), which skips a missing
  table whole at whatever level it is missing. A release invalidates once for every 32 pages it
  frees.
- **Page tables are given back.** `freeUserTables` frees each table that lies entirely inside a
  released, decommitted or replaced range and maps nothing. A table reaching outside the range
  stays.
- **The logarithm of the number of spans.** A reservation's spans, and an address space's
  reservations, are each a balanced tree ([range_allocator.h](../include/kernel/range_allocator.h))
  that also finds the lowest aligned hole wide enough. Its nodes are
  [charged](memory.md#kernel-memory-charges) to the address space, which bounds what a process can
  make the kernel hold by splitting spans.
- **Every span of the reservation, in two cases:** revoking, write-protecting or aging a pageset's
  pages, and a release that unmapped a pageset, which checks whether another span still shows it. A
  reservation that maps no pageset never pays for either.

One spinlock for each address space (`AddressSpace::regionLock_`) covers its faults, all of the
operations above and the memory sweeps, so a process's threads fault one at a time and wait behind
an operation over many mapped pages. The lock is held at dispatch level, which the [sampling
profiler](../../library/trace.md#sampling) interrupts, so time spent waiting for it is sampled.

## The low 4 GB

Nothing is mapped below `kUserArenaStart`, 4 GB and 64 KB, in any process. A 32-bit value mistaken
for a pointer therefore faults, as does one with a small offset added, and V8 relies on that. The
kernel starts every arena there, and refuses to place the Loader's image, the one image it places
itself, any lower ([loader.cpp](../process/loader.cpp)).

Programs are position-independent executables because of this. x86-64 code generated for a fixed
address refers to its own image with 32-bit absolute addresses, which cannot reach above 4 GB.
Position independence also lets the Loader place each program
[at random](../../library/address-randomization.md).

## Decisions

- **No nested reservations.** A separate top-level reservation for each part gives a program what
  Fuchsia's child VMARs do.
- **No commit charge.** V8 reports a refused commit as out of memory, and never sees one here, as on
  Linux with overcommit.

## Testing and measuring

The suite's `useLargeReservations` ([reservations.cpp](../../apps/testsuite/reservations.cpp))
checks ceilings, decommitting, replacing a range while another thread maps, alignment, that page
tables are given back, that nothing goes in the low 4 GB, and lending. `measure=reservations` times
a reservation of many spans, made by protecting alternate pages of one allocation, and one of the
size of V8's sandbox:

```sh
tools/run.py test x86_64 --headless --tests measureReservations --command-line measure=reservations
```

On 2026-12-26, with the test build under KVM on a Core i9-9980XE, over three runs:

| Spans | Building them | `vmarProtect` of a page in the middle | Closing |
|---|---:|---:|---:|
| 10,000 | 6 ms | Under 1 us | 1 to 2 ms |
| 50,000 | 40 to 46 ms | 1 us | 8 to 9 ms |

| Step on 1,376 GB | Time |
|---|---:|
| Reserving it, and allocating it inaccessible | 3 to 4 us |
| Committing 1 GB and touching 512 pages of it | 647 to 681 us |
| Protecting all of it | 346 to 383 us |
| Decommitting all of it | 766 to 805 us |
| Releasing all of it | 2 to 3 us |
