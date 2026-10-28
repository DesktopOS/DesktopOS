# Large reservations for V8 and Chromium

Status: proposal, 2026-10-17, with gaps 1 to 6 and 9 and the first three phases done; the rest
is proposed. The upstream figures come from V8 and Chromium `main` as fetched on that date; the
Chromium port's first milestone pins a release (see
[the Chromium proposal](../../../DesktopOS-Ports/chromium/README.md)), and these figures should be checked
again against it.

A Chromium renderer reserves about 1.4 TB of address space before it runs any script, and
then commits, decommits and changes the protection of small pieces of it for as long as it
runs. Physical memory is not the problem: the kernel already overcommits, and an untouched
reservation costs no pages ([memory.md](memory.md)). What it needs is that each of these
operations can be expressed, and costs time in proportion to the pages actually in a range
rather than its size.

## What V8 and Chromium reserve

| Reservation | Size | Alignment | Source |
|---|---|---|---|
| V8 sandbox | 1 TB, plus 64 GB of guard region in front and 288 GB behind: 1,376 GB in one reservation | 4 GB | `kSandboxSize`, `kSandboxGuardRegionSize`, `kAdditionalTrailingGuardRegionSize` in [v8-internal.h](https://github.com/v8/v8/blob/main/include/v8-internal.h); `Sandbox::Initialize` in [sandbox.cc](https://github.com/v8/v8/blob/main/src/sandbox/sandbox.cc) |
| Pointer compression cage | 4 GB, at the start of the sandbox | 4 GB | `kPtrComprCageReservationSize` in v8-internal.h |
| WebAssembly memories | 8 GB per 32-bit memory, 16 GB per 64-bit memory, inside the sandbox | page | `kFullGuardSize32` in [backing-store.cc](https://github.com/v8/v8/blob/main/src/objects/backing-store.cc), `kMaxMemory64Size` in [wasm-limits.h](https://github.com/v8/v8/blob/main/src/wasm/wasm-limits.h) |
| Code range | 128 to 512 MB depending on architecture and build, outside the sandbox, executable | page | `kMaximalCodeRangeSize` in [globals.h](https://github.com/v8/v8/blob/main/src/common/globals.h) |
| Trusted space and pointer tables | 512 MB to 1 GB of trusted range; tables of 64 to 512 MB, committed as they fill | page | `kMaximalTrustedRangeSize`, `kExternalPointerTableReservationSize` and others in v8-internal.h and globals.h |
| PartitionAlloc regular and BRP pools | 2 × 16 GiB, in one reservation | 32 GiB | `kPoolMaxSize` in [partition_alloc_public_constants.h](https://chromium.googlesource.com/chromium/src/+/main/base/allocator/partition_allocator/src/partition_alloc/partition_alloc_public_constants.h); `PartitionAddressSpace::Init` in [partition_address_space.cc](https://chromium.googlesource.com/chromium/src/+/main/base/allocator/partition_allocator/src/partition_alloc/partition_address_space.cc) |
| PartitionAlloc configurable pool | Up to 16 GiB, inside the V8 sandbox, for ArrayBuffers | its size | partition_address_space.cc |
| Oilpan (Blink's garbage-collected heap) | 4 GB, or 16 GB with the larger cage | its size | `kCagedHeapMaxReservationSize` in [api-constants.h](https://github.com/v8/v8/blob/main/include/cppgc/internal/api-constants.h) |

V8 reserves the full sandbox when a quarter of user space is at least 1 TB. It takes user
space to be half of the CPU's virtual address bits on x86-64, half of 48 bits on most other
targets, and no more than the platform's `SysInfo::AddressSpaceEnd`, which a DesktopOS port
would report as `kUserAddressLimit` ([memory.h](../include/kernel/memory.h)). Both ports
give user space 47 bits, 128 TB, so the full sandbox fits many times over. If the
reservation fails, V8 falls back to a "partially reserved" sandbox that lacks the security
properties the sandbox exists for.

V8 also checks that the lowest 4 GB and 4 KB of the address space are inaccessible, so a
small integer mistaken for a pointer faults (`GetZeroSegmentSize` and
`kSmiAddressRange` in [sandbox.h](https://github.com/v8/v8/blob/main/src/sandbox/sandbox.h)).

## The operations they use

V8's platform layer and PartitionAlloc's page allocator are thin wrappers over a handful of
operations. On POSIX systems they are written as follows
([platform-posix.cc](https://github.com/v8/v8/blob/main/src/base/platform/platform-posix.cc),
[page_allocator_internals_posix.h](https://chromium.googlesource.com/chromium/src/+/main/base/allocator/partition_allocator/src/partition_alloc/page_allocator_internals_posix.h)):

| Operation | POSIX form | Required behavior | DesktopOS |
|---|---|---|---|
| Reserve | `mmap(PROT_NONE)`; aligned by reserving the size plus the alignment and unmapping both ends | Costs no pages and no page tables; may become accessible later | Works, with a read/write ceiling ([1](#1-inaccessible-memory-and-its-ceiling)); `vmarReserve` and `vmarAlloc` also align directly ([5](#5-aligned-placement)). Within libc's 1 TB reservation, which is smaller than the sandbox ([gap 8](#8-one-libc-reservation)) |
| Commit | `mprotect(PROT_READ \| PROT_WRITE)` | Pages are zero-filled on first touch | Works |
| Change permissions | `mprotect`, including RW to RX and RWX for code | Within what the process may do | Works for a program declaring `jit` ([executable memory](../../library/loader.md#executable-memory)) |
| Discard | `madvise(MADV_DONTNEED)` or `MADV_FREE` | Frees the pages but keeps the mapping and its protection | `vmarDecommit` ([2](#2-discard-and-atomic-replacement)) |
| Decommit | `mmap(MAP_FIXED, PROT_NONE)` over committed memory | Atomically replaces the range with inaccessible, zero-filled memory | `vmarAlloc` with `kVmarReplace` ([2](#2-discard-and-atomic-replacement)) |
| Free | `munmap` | | Works, in time following what is mapped ([3](#3-cost-proportional-to-the-range)) |

V8's Fuchsia platform does the same with child VMARs, and PartitionAlloc's Fuchsia allocator
decommits with `ZX_VMO_OP_DECOMMIT` over a mapping. DesktopOS reservations are close to
Zircon's model, which makes [platform-fuchsia.cc](https://github.com/v8/v8/blob/main/src/base/platform/platform-fuchsia.cc)
the better template for a native V8 platform, as Crashpad's Fuchsia backend is for crash
capture in the [Chromium proposal](../../../DesktopOS-Ports/chromium/README.md#fuchsia-as-the-template).

## Gaps

In priority order. The first two made the operations above impossible or unsafe, and the
next four would have made them too slow once a renderer has real work in it; those six are
closed, and so is the ninth.

### 1. Inaccessible memory and its ceiling

Closed. Every mapping has a ceiling fixed when it is made, which `vmarProtect` can never
exceed, and `vmarAlloc` and `vmarMap` take it separately from the starting protection
(`maximumProtection` in `VmarAllocRequest` and `VmarMapRequest`,
[vmar.h](../../common-include/base/system/vmar.h)). An allocation needs the handle rights
for its ceiling's reading and writing, so a handle with only `kAlloc` can make guards and
nothing else; execute stays outside an anonymous ceiling and is decided by the handle
`vmarProtect` is called through. A `kNoAccess` ceiling is a guard that can never
be opened.

libc's anonymous `mmap` asks for a read/write ceiling whatever it starts with, as POSIX's
`mprotect` allows, so `mmap(PROT_NONE)` followed by `mprotect` is how memory is reserved and
committed. The `vmarAlloc` overload taking separate arguments rather than a request, and
`VmarRef::alloc` without a ceiling, use the protection as the ceiling.

### 2. Discard and atomic replacement

Closed, with two calls rather than the one first proposed:

- `vmarDecommit` frees a fully mapped range's pages under one hold of the region lock and
  keeps its records and protection: anonymous pages, the copies a copy-on-write span took,
  and their compressed blocks are freed, and a pageset's pages are only unmapped, so the
  next touch reads zero or the pageset's page again. It needs `kWrite`, since it replaces
  what memory holds, and refuses a range with a hole. libc's `madvise` gives `MADV_DONTNEED`
  and `MADV_FREE` to it; `MADV_FREE` discards at once rather than when memory runs short,
  and a lazy version, like a [volatile pageset](memory.md#volatile-memory-and-pressure), is
  an optimization to measure later. `posix_madvise(POSIX_MADV_DONTNEED)` discards nothing,
  since POSIX advice may not change what memory holds; glibc does the same.
- `vmarAlloc` with `kVmarReplace` releases whatever is in a range and makes it new anonymous
  memory in the same hold of the lock, so the addresses are never free for another thread
  to take. libc's `MAP_FIXED` uses it whatever the range holds, pageset mappings included.
  `kVmarExclusive` refuses a range with anything in it, which is how libc honors an `mmap`
  hint without returning memory already in use.

madvise belongs to mlibc's Linux option, which the port leaves off, so libbase defines it
beside its sysdep and [vm-flags.h](../../library/base/mlibc/include/abi-bits/vm-flags.h)
declares it.

### 3. Cost proportional to the range

Closed. Release, decommit and protection changes walk the tables with `walkUserRange`
([user_walk.h](../include/kernel/user_walk.h)), which skips a missing table whole at
whatever level it is missing and visits only the leaf tables that exist, so the cost follows
the memory mapped rather than the size of the range. Stepping a page at a time from the root
had made releasing a 1,376 GB inaccessible span 360 million steps, at `munmap`, at an
`mprotect` across it and at exit. A release unmaps 32 entries between invalidations on both
ports, which on x86-64 is one shootdown per batch where a small release used to send one per
page.

### 4. Page tables are freed

Closed. Once a release, a decommit or a replacing allocation has unmapped a range,
`freeUserTables` frees every table lying entirely inside it that maps nothing, at every level
below the root, and clears its parent's entry; a table reaching outside the range stays, so
no per-table count is needed. The pages are freed after invalidating all of the address
space's user translations, which drops the cached entries above a table that could still
lead a walk to it: a cr3 reload on the processors running the address space on x86-64, and
`tlbi vmalle1is` on aarch64. They leave `tablePages()`, which the
[page limit](memory.md#per-process-limits) counts.

Tables now go away while an address space lives, so every walk of them holds its region
lock; `AddressSpace::touch` had looked entries up without it.

### 5. Aligned placement

Closed. `vmarReserve` and `vmarAlloc` take an alignment, zero for a page or a power of two
no smaller than one, and place at the lowest multiple of it with room; a requested start
off the alignment is `kInvalid`. The search descends only into parts of the span table with
a hole wide enough ([gap 6](#6-the-span-table)).

### 6. The span table

Closed. A `RangeAllocator` ([range_allocator.h](../include/kernel/range_allocator.h)), which
holds each reservation's spans and the address space's reservations, is an AVL tree of spans
ordered by address. Each node also holds its subtree's first start, last limit and widest
hole between two spans, so lookup, splitting, merging and finding the lowest aligned hole
that fits take time logarithmic in the number of spans, apart from the spans an edit adds or
removes. Edits run under the region lock, which every fault in the process takes, so their
cost is also the faults'.

An edit allocates every node it may need before changing anything, so a refused or failed
edit still changes nothing. They are allocated under the region lock rather than before it,
as first proposed, since how many an edit needs depends on the table; the kernel heap allows
that. Each node is charged to the address space's
[account](memory.md#kernel-memory-charges), so the kernel memory limit bounds what a process
can make the kernel hold by calling `mprotect`, which it could not before.

The loops over a range in a reservation (protecting, releasing, decommitting, allocating
over pagesets, the compression sweep) visit only the spans in it. Three still visit every
span of a reservation: revoking or write-protecting a pageset page, which cannot tell from an
offset where a reservation shows it, and, after a release that unmapped a pageset, checking
whether any span still shows it. A reservation that maps no pageset never reaches them, and
V8's heaps map none; the C library's heap reservation holds every file mapping, and an index
of each reservation's pageset spans would bound them if that measures badly.

A host benchmark of the vector with 16-byte payloads, alternating spans, and one page
replaced and restored in the middle, against the tree with 4-byte payloads (Apple M1 Pro,
Apple `clang++ -O2`, 2026-10-17):

| Spans | Vector `replace` | Tree `replace` | Vector `findFree` (4 GB, no fit) | Tree `findFree` |
|---|---:|---:|---:|---:|
| 1,000 | 7.9 us | 0.17 us | 0.5 us | 0.003 us |
| 10,000 | 26.6 us | 0.25 us | 4.5 us | 0.003 us |
| 50,000 | 114 us | 0.31 us | 22.6 us | 0.003 us |

The guest's figures are under [measuring](#measuring).

### 7. One spinlock per address space

Faults, protection changes, releases and the compression sweep all take `regionLock_` at
dispatch level, so V8's many threads fault one at a time, and each waits behind any long
operation. With gaps 3 and 6 closed, the long operations are those over many mapped pages;
measure the contention under a JavaScript and WebAssembly workload before deciding whether
to switch to a sleeping or reader/writer lock. That change touches every caller and is not
needed for correctness.

### 8. One libc reservation

libc places every anonymous `mmap` in one process-wide 1 TB reservation
([memory.cpp](../../library/base/memory.cpp)). The 1,376 GB sandbox doesn't fit in it, a
`MAP_FIXED` address outside it fails, and a hint outside it is dropped.

**Proposed:** the native V8 platform and PartitionAlloc backend reserve their own
reservations with `vmarReserve` rather than through `mmap`. This also helps in other ways:

- Each reservation can be labelled (`v8-sandbox`, `partition-alloc`), so fault reports name it
  ([locating a fault](../../library/loader.md#locating-a-fault)).
- V8 gives the sandbox a maximum permission of read/write, so no executable page ever lies
  inside it. If V8 keeps only a handle to the sandbox duplicated without `kExecute`, the
  kernel enforces that, since every allocation, mapping and protection change is checked
  against the rights of the handle it is made through.
- Addresses inside a reservation that no span covers are already inaccessible and cost
  nothing, so the sandbox and its guard regions need no records at all until V8 allocates
  in them.

libc's reservation stays as it is. The rest of Chromium's `mmap` calls are ordinary sizes.

V8's platform reserves its own this way. PartitionAlloc still commits, discards and decommits with
`mprotect`, `madvise` and `mmap(MAP_FIXED)`, including in the pool for ArrayBuffers that Chromium
places inside the sandbox. V8 lends each reservation it makes to the C library
(`lendReservation` in [memory.h](../../user-include/base/memory.h); see
[the C library](../../library/README.md#the-c-library)), through the handle it keeps, without
`kExecute` for the sandbox, so those calls reach the pool with exactly V8's rights there.

### 9. The low 4 GB is unmappable

Closed. Nothing is ever mapped below `kUserArenaStart`
([vmar.h](../../common-include/base/system/vmar.h)), 4 GB and 64 KB, in any process: it is
the bottom of every arena, reservations exist only inside an arena, and the kernel refuses
to place the Loader's image, the one image it places itself, below it
([loader.cpp](../process/loader.cpp)). A V8 platform reports it as the zero segment's size,
which covers the 4 GB and 4 KB V8 asks for. `lowAddresses` in
[reservations.cpp](../../apps/testsuite/reservations.cpp) checks that neither a reservation
nor `mmap` can place anything there, and that the program, its stack and its heap are above
it.

Programs are position-independent executables, so they go wherever the arena has room.
x86-64 code generated for a fixed address in the small code model addresses the image with
32-bit absolute relocations, so it cannot be linked above 4 GB; position-independent code
addresses it relative to the program counter.

- The tree compiles program code `-fPIE` and links programs with `-pie`
  ([meson.build](../../meson.build)). The Loader reserves a program before its libraries, so
  it lands at the bottom of the arena, and relocates it as it does a library
  ([loader.md](../../library/loader.md#image-placement-and-relocation)).
- clang's DesktopOS driver compiles and links programs that way by default, and so does
  Rust's target ([toolchain](../../toolchain/README.md#the-target)). A `-no-pie` program is
  placed at `0x100010000` and lld generates its ThinLTO code position-independent; lld
  otherwise chooses code for a fixed address by itself, whatever the objects were compiled
  with.
- The Loader is the one fixed image: the kernel places it at its link address,
  `0x100010000`, and mlibc's static startup assumes a load bias of zero. It is linked with
  the same position-independent ThinLTO code.

Programs linked before this, such as Doom in the ports repository, were linked at
`0x400000`, and the Loader can no longer reserve their addresses; they need relinking.

What it costs, measured on 2026-10-18 by relinking production programs from the build's
ThinLTO archives with `ld.lld`, at `0x400000` with code for a fixed address and with `-pie`:

| Program | `.text`, x86-64 | `.text`, aarch64 | Relocated data | Relative relocations |
|---|---:|---:|---:|---:|
| Compositor | +0.6% | +0.07% | 6 KB | 618 |
| Terminal | +1.1% | | 5 KB | 507 |
| zsh | +1.8% | +0.2% | 8 KB | 3,152 |
| ssh | +2.0% | | 9 KB | 636 |
| openssl | +4.1% | | 61 KB | 5,532 |
| python | +6.4% | +2.2% | 372 KB | 19,482 |

The x86-64 code grows with addresses loaded relative to the program counter rather than as
32-bit immediates, indexed globals that need the table's address in a register first, and
relative jump tables, which also make `.rodata` smaller. The relocated data, pointers in
read-only data such as vtables, moves to `.data.rel.ro`, which the Loader copies and
relocates for each process rather than sharing. For scale, `libbase.so`, `libc++.so` and
`libbase-cpp.so`, which every process loads, have about 3,000 relative relocations, and
`libskia.so` 11,280. Speed was not measured: the only machine was the Apple M1 host, where
x86-64 runs under QEMU's interpreter, which would not show the difference.

Placing programs at a random address, which position independence now allows, is not done;
neither is placing libraries randomly.

## Measuring

`tools/run.py test aarch64 --headless --command-line measure=reservations` runs
`measureReservations` in [reservations.cpp](../../apps/testsuite/reservations.cpp) before the
rest of the suite. It gives a reservation 10,000 and then 50,000 spans by making alternate
pages of one allocation read-only, and times building them, closing and reopening one page
in the middle, an allocation that fits nowhere, and closing the reservation. Then it times a
reservation shaped like V8's sandbox, 1,376 GB at 4 GB alignment allocated inaccessible:
committing a gigabyte and touching a page in each 2 MB of it, closing all of it, decommitting
it and releasing it.

On 2026-10-17, QEMU's interpreter (TCG) with four processors on an Apple M1 Pro, nothing else
running, one run each, with the span table a sorted vector and then a tree:

| Spans | Building them | `vmarProtect` | A search that fits nowhere | Closing |
|---|---:|---:|---:|---:|
| 10,000, vector | 2.2 s | 776 us | 56 us | 2 ms |
| 10,000, tree | 41 ms | 6 us | 4 us | 9 ms |
| 50,000, vector | 55.7 s | 4,083 us | 255 us | 12 ms |
| 50,000, tree | 222 ms | 6 us | 4 us | 50 ms |

Closing the reservation is slower with the tree, since its spans are freed one node at a
time rather than as one vector; it is the only step that grows with the number of spans.

| Sandbox step | Vector | Tree |
|---|---:|---:|
| Reserving and allocating | 174 us | 175 us |
| Committing and touching 512 pages | 4.6 ms | 4.1 ms |
| Closing all 1,376 GB | 1.1 ms | 1.2 ms |
| Decommitting | 5.2 ms | 4.7 ms |
| Releasing | 76 us | 66 us |

The sandbox steps were not measured before [gap 3](#3-cost-proportional-to-the-range) closed;
each would have been 360 million steps.

## Already in place

- **Address-space size:** 47 bits of user space on both ports.
- **Overcommit:** reserving costs no pages, and committing can't fail; a page that can't be
  produced at touch time leads to reclaim and then the out-of-memory kill
  ([memory.md](memory.md#reclamation)), as on Linux with overcommit. V8 reports a refused
  commit as out of memory, and will not see one here.
- **Per-process limits:** `processSetLimit` with `ProcessLimit::kPages` counts owned pages,
  not address space, so a renderer can be capped even though it reserves 1.4 TB.
- **JIT:** a `jit` program may map memory writable and executable at once, or switch it with
  `mprotect`. On aarch64, user mode can clean and invalidate caches by address and read
  `CTR_EL0` (`SCTLR_UCI` and `SCTLR_UCT` in [start.S](../arch/aarch64/start.S)), which V8's
  instruction-cache flush needs.
- **Trap handling:** WebAssembly bounds checks by fault can use the POSIX trap handler
  through `sigaction` ([exceptions.md](../exceptions.md)).

## Not needed

- **Nested reservations:** a separate top-level reservation per subspace gives V8 what
  Fuchsia's child VMARs do.
- **A commit charge:** the kernel overcommits, and V8 runs on Linux's overcommit.
- **Large pages and memory protection keys:** V8 and PartitionAlloc use them where present
  but don't require them. Large pages for committed heap ranges are worth measuring later.

The reservations above are anonymous memory and don't need pagesets. Chromium's shared
memory does, and a pageset has no size limit of its own (see
[Pageset slot tables](memory.md#pageset-slot-tables)).

## Phases

Each phase is testable on its own with `tools/run.py test aarch64 --headless` and x86_64.

1. **Semantics:** done, including the arena above 4 GB
   ([gap 9](#9-the-low-4-gb-is-unmappable)). `useLargeReservations` in
   [reservations.cpp](../../apps/testsuite/reservations.cpp) checks an inaccessible
   reservation committed by `mprotect`, a decommitted range reading as zero with its
   protection kept, a concurrent `mmap` never landing inside a range `MAP_FIXED` is
   replacing, aligned reservations and allocations, and nothing below the arena.
2. **Cost:** done. `useLargeReservations` touches a page in each of 64 gigabytes of a
   512 GB reservation and checks that `tablePages()` returns to its earlier value after a
   decommit and after a release.
3. **Scale:** done, and measured under [measuring](#measuring).
4. **With V8 running:** measure region-lock contention, a lazy `MADV_FREE`, large pages, and
   randomized placement, which the gap-augmented tree makes cheap. Randomized placement is
   proposed in [address-randomization-proposal.md](../../library/address-randomization-proposal.md);
   see also the entropy point in the [Chromium proposal](../../../DesktopOS-Ports/chromium/README.md).
