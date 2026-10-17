# Large reservations for V8 and Chromium

Status: proposal, 2026-10-17, with gaps 1 to 5 closed; the rest is proposed. The
upstream figures come from V8 and Chromium `main` as fetched on that date; the Electron
port's first milestone pins a release (see [the Electron proposal](../../ports/electron/README.md)),
and these figures should be checked again against it.

A Chromium renderer reserves about 1.4 TB of address space before it runs any script, and
then commits, decommits and changes the protection of small pieces of it for as long as it
runs. Physical memory is not the problem: the kernel already overcommits, and an untouched
reservation costs no pages ([memory.md](memory.md)). What needs to change is that some
of these operations can't be expressed, and others cost time in proportion to the size of a
range rather than the pages actually in it.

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
capture in the [Electron proposal](../../ports/electron/README.md).

## Gaps

In priority order. The first two made the operations above impossible or unsafe, and are
closed; the next four would make them too slow once a renderer has real work in it.

### 1. Inaccessible memory and its ceiling

Closed. Every mapping has a ceiling fixed when it is made, which `vmarProtect` can never
exceed, and `vmarAlloc` and `vmarMap` take it separately from the starting protection
(`maximumProtection` in `VmarAllocRequest` and `VmarMapRequest`,
[vmar.h](../../common-include/base/system/vmar.h)). An allocation needs the handle rights
for its ceiling's reading and writing, so a handle with only `kAlloc` can make guards and
nothing else; execute stays outside an anonymous ceiling and is decided by the handle
`vmarProtect` is called through, as before. A `kNoAccess` ceiling is a guard that can never
be opened.

libc's anonymous `mmap` asks for a read/write ceiling whatever it starts with, as POSIX's
`mprotect` allows, so `mmap(PROT_NONE)` followed by `mprotect` is how memory is reserved and
committed. The two-argument `vmarAlloc` overload and `VmarRef::alloc` keep the protection as
the ceiling.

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
  to take. libc's `MAP_FIXED` uses it whatever the range holds, pageset mappings included,
  so there is no longer a release path for it. `kVmarExclusive` refuses a range with
  anything in it, which is how libc honors an `mmap` hint without returning memory already
  in use; before it, a hint over local memory returned that memory.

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
off the alignment is `kInvalid`. Finding it is still a walk of the sorted table until
[gap 6](#6-the-span-table-is-a-sorted-vector) is closed.

### 6. The span table is a sorted vector

Each reservation's spans live in a `RangeAllocator`
([range_allocator.h](../include/kernel/range_allocator.h)): a sorted vector. `replace`, which
every `vmarProtect` and fixed-address `vmarAlloc` goes through, builds a whole new vector and swaps it in,
and `findFree` searches from the bottom. Both run with the region lock held, so the copy
also holds up every fault in the process. V8 and PartitionAlloc change protection at page
and slot-span granularity, so a busy renderer could have thousands of spans or more; how
many should be measured once V8 runs.

A host benchmark of the unchanged header with 16-byte payloads, alternating spans, and
one page replaced and restored in the middle (Apple M1 Pro, `clang++ -O2`, 2026-10-17):

| Spans | `replace` | `findFree` (4 GB, no fit) |
|---|---|---|
| 1,000 | 7.9 us | 0.5 us |
| 10,000 | 26.6 us | 4.5 us |
| 50,000 | 114 us | 22.6 us |

A real `Mapping` is larger and holds a `PagesetRef`, and a guest under emulation is slower,
so these are lower bounds. Each `replace` also allocates a vector as large as the whole
table from the kernel heap. None of it is charged to the process: the
[kernel memory charge](memory.md#kernel-memory-charges) counts the `Vmar` object, not its
spans, so a process can grow the kernel heap without limit by calling `mprotect`.

**Proposed:** an intrusive balanced tree of spans, ordered by address and augmented with the
largest free gap in each subtree. That makes lookup, split, merge and aligned first fit
logarithmic. Nodes are allocated before the lock is taken (an edit splits at most two
spans), which keeps the current property that a refused or failed edit changes nothing.
Each node is charged to the address space's account. The reservation table, `regions_`,
can share the type, though it stays small.

### 7. One spinlock per address space

Faults, protection changes, releases and the compression sweep all take `regionLock_` at
dispatch level, so V8's many threads fault one at a time, and each waits behind any long
operation. Gaps 3 and 6 are the long operations. Once they are fixed, measure the contention
under a JavaScript and WebAssembly workload before deciding whether to switch to a
sleeping or reader/writer lock; that change touches every caller and is not needed for
correctness.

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

### 9. The low 4 GB is mappable

V8 asks the platform how much of the bottom of the address space is unmappable and only
enables its small-integer mitigation if it covers 4 GB and 4 KB. A process's arena starts at
64 KB (`kUserArenaStart`), executables are linked at `0x400000` (`program_load_address` in
[meson.build](../../meson.build), and the toolchain's default; see
[toolchain](../../toolchain/README.md)), and placement is lowest-first, so libc's
reservations take the low addresses before a program's own code runs.

Moving the arena alone does not help while programs are linked at `0x400000`, and moving
the link address is not free on x86-64. Every program there is compiled without `-fPIC` or
`-fPIE` in the small code model, which addresses the program's own code and data with 32-bit
absolute relocations (`R_X86_64_32` and `R_X86_64_32S`), so a program cannot be linked above
4 GB. With the toolchain's default image base at `0x100400000`, the SDK fixtures in an x86-64
test build failed to link for that reason, while the same fixtures linked and ran on aarch64,
whose small code model reaches 4 GB either side of the program counter with `adrp`
(2026-10-17). macOS can put its images above a 4 GB zero page because they are
position-independent.

**Proposed:** either of the following on x86-64, then move `kUserArenaStart` and the link
address above 4 GB and 4 KB and report the arena's start as the zero-segment size. Processes
the Loader builds get their arena from `kUserArenaStart` in `processCreate`
([process.cpp](../syscall/process.cpp)).

- Programs built as PIEs. The Loader ([image.cpp](../../services/loader/image.cpp)) and the
  kernel's own loader ([loader.cpp](../process/loader.cpp)) accept only `ET_EXEC` programs,
  so both would have to place and relocate `ET_DYN` ones, the kernel's without the Loader's
  relocation code.
- Code generated position-independent (`-fPIE`) for programs still linked at a fixed
  address, which loads as today. Every compilation would have to do it: the tree's, the
  SDK's, Rust's (its target's relocation model) and hand-written assembly.

Either changes the toolchain's default, and changing a patch rebuilds LLVM, since the patch
reset touches `Triple.h`: 2,351 steps, 18 minutes at `-j6` on an M1 Pro with test suites
running alongside (2026-10-17). SDK programs built before the move, such as Doom in the ports
repository, would need relinking.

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
running, with the span table still a sorted vector:

| Spans | Building them | `vmarProtect` | A search that fits nowhere | Closing |
|---|---:|---:|---:|---:|
| 10,000 | 2.2 s | 776 us | 56 us | 2 ms |
| 50,000 | 55.7 s | 4,083 us | 255 us | 12 ms |

| Sandbox step | Time |
|---|---:|
| Reserving and allocating | 174 us |
| Committing and touching 512 pages | 4.6 ms |
| Closing all 1,376 GB | 1.1 ms |
| Decommitting | 5.2 ms |
| Releasing | 76 us |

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

Pagesets are capped at 1 GB because their slot table is flat (`Pageset::kMaxSize` in
[pageset.h](../include/kernel/pageset.h)). The reservations above are anonymous memory and
don't need pagesets; Chromium's shared memory might, and that is a separate question.

## Proposed phases

Each phase is testable on its own with `tools/run.py test aarch64 --headless` and x86_64.

1. **Semantics:** done except the arena above 4 GB, which waits on position-independent
   code for x86-64 ([gap 9](#9-the-low-4-gb-is-mappable)). `useLargeReservations` in
   [reservations.cpp](../../apps/testsuite/reservations.cpp) checks an inaccessible
   reservation committed by `mprotect`, a decommitted range reading as zero with its
   protection kept, a concurrent `mmap` never landing inside a range `MAP_FIXED` is
   replacing, and aligned reservations and allocations.
2. **Cost:** done. `useLargeReservations` touches a page in each of 64 gigabytes of a
   512 GB reservation and checks that `tablePages()` returns to its earlier value after a
   decommit and after a release.
3. **Scale:** the tree-based span table with gap search and charged nodes. Measure
   `mprotect` at 10,000 and 50,000 spans in the guest before and after.
4. **With V8 running:** measure region-lock contention, a lazy `MADV_FREE`, large pages, and
   randomized placement, which the gap-augmented tree makes cheap (see the entropy point in
   the [Electron proposal](../../ports/electron/README.md)).
