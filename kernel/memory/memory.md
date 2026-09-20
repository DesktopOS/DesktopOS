# Memory accounting and reclamation

DesktopOS overcommits memory. Reserving address space does not reserve physical
pages; pages are allocated on demand. This permits large, mostly untouched mappings
such as thread stacks, but an allocation can fail when a page is touched.

The kernel responds to shortages by reclaiming memory and, if necessary, terminating
a process. It also reports usage and pressure to user space. There is no swap device
or enforced commit limit.

## Reclamation

[reclaim.cpp](reclaim.cpp) runs a low-priority sweep every 250 ms. When free pages
fall below a fixed threshold of one sixteenth of free memory at reclaimer startup,
it tries to recover the shortfall:

1. Compress private anonymous pages, then eligible anonymous pagesets. Compression
   is skipped when free pages are below half the sweep's low-water mark.
2. Reclaim pages from the reclaim list. Volatile pagesets are inserted at the front;
   pager-backed cache pages are also on this list. A pageset that yields pages moves
   to the back, so subsequent passes do not always select the same one.

Thus the background sweep tries compression before traversing the reclaim list;
volatile pages are not a separate step before compression. Dirty file pages remain
resident until the pager collects them.

The fault path in [address_space.cpp](address_space.cpp) differs: after allocation
failure it tries reclamation once, then process termination once, and retries when
those steps make progress. It does not compress. Reclamation runs after releasing
the region lock because it can acquire locks in other address spaces.

`Process::largest()` selects a running user process by private resident pages plus
the storage occupied by its compressed pages. The faulting thread waits for victim
teardown with a bounded timeout unless it selected itself. A failure after these
attempts propagates to the fault handler. There is no importance-based victim
policy. The ranking is tested by
[largest_test.cpp](../process/largest_test.cpp) rather than from user space, which
would mean emptying the machine to reach it.

A fault taken by a process that is already ending does not kill. Such a process is
running to its trap return and will not spend what a kill would recover, and
`Process::largest()` skips the process itself, so without this a victim's own dying
fault ends a second, unrelated process -- in practice a service, those being what is
left once the runaway is exiting.

## Per-process limits

`AddressSpace::setPageLimit` bounds how much memory of its own an address space may
hold, counted as private plus compressed pages -- what ending the process would give
back, and so the same figure `Process::largest()` ranks by. Zero, the default, is no
bound.

It is enforced at fault time and only against a thread running in that address space:
a fault is where memory of one's own comes from, and a process at or over its limit is
ended on the next one it takes. The end runs `endOverLimitProcess` in
[reclaim.cpp](reclaim.cpp), which opens the same reserve region an out-of-memory kill
does and for the same reason.

Nothing reclaims to bring a process back under, and lowering a limit below what is
already held frees nothing -- it ends the process at its next fault. A process is ended
rather than having an allocation refused, because a limit enforced by refusal is
enforced by whatever the program does about a refusal.

`processSetPageLimit` is the system call, gated on `ProcessRights::kTerminate`, since
ending the process is what it can cause. `endsAProcessOverItsLimit` in the test suite
uses it: the child bounds itself and runs past the bound, which reaches the same
teardown an out-of-memory kill runs without the machine having to be emptied first.

## Simulating a shortage

Everything that decides whether the machine is short reads one number: free pages for the
sweep, free pages plus the cache for the level. `setSimulatedShortage` in
[reclaim.cpp](reclaim.cpp) subtracts a count from that number wherever it is read and
nowhere else. Compression, reclamation and the level then run as they would against a real
shortage, while every page is still there for whoever asks -- no allocation is refused
because of it.

It exists for the tests. Reaching these paths by actually emptying the machine refuses
allocations in every process at once, across code that is not all hardened for it, so a
failure is as likely to be a service dying as anything about reclamation.
`purgesVolatileUnderPressure` uses it; the out-of-memory kill path cannot, because it is
reached only from an allocation that genuinely failed, and `endsAProcessOverItsLimit`
bounds one process instead.

`systemSimulateShortage` is the system call. It is answered only by a test build; a
production kernel returns `kNoCall`. The call is declared in both so that the numbers of
the calls after it do not move.

## The reserve

[reserve.cpp](reserve.cpp) keeps `kReservedPages` (4 MiB, in
[physical.cpp](physical.cpp)) back from ordinary allocation. Only a thread inside a
`MemoryReserve::Region` may take those pages; every other request fails while the
reserve stands.

Releasing memory takes memory. Destroying an object runs a destructor, which may need
a list node or a slab to cut one from before it can give a gigabyte back; a wait needs
a wait block; `Process::exit` takes a snapshot of the thread list. All of that runs at
the emptiest moment there is, because an out-of-memory kill is reached only where an
ordinary allocation has already failed. An allocation that fails there throws out of a
destructor, and `Object::close` -- an `intrusive_ptr` going out of scope -- has nothing
between it and `std::terminate`.

Regions are opened by the paths that give more back than they take: `Object::close`
around the delete, `Process::teardown`, `Thread::terminateSelf`, the reaper's loop,
`killLargestProcess` and `reclaimPages`. They nest, and belong to the thread rather
than the processor.

The line is approximate by up to one magazine per processor: a page already cached in a
magazine is handed out without consulting it. Refilling a magazine never draws on the
reserve, so the dip is bounded by what the magazines held when the line was crossed.

## Accounting

| Count | Meaning |
|---|---|
| Resident pages | Pages mapped into an address space; shared pages count in each mapper |
| Private pages | Resident pages owned by that address space, including copy-on-write copies |
| Compressed pages/bytes | Logical pages held compressed and their charged store occupancy |
| Kernel pages | Pages committed for kernel allocations |
| Cached pages | Resident pager-backed pages, including dirty pages |
| Store pages | Physical pages allocated to compressed storage |

Mapping and release operations report actual changes, including page-table pages.
`AddressSpace` owns the counters because a VMAR can be accessed through handles in
other processes. A copy-on-write fault increases private usage without increasing
resident usage. Releasing a compressed entry frees its store block without
subtracting a resident page again.

Kernel commits, cache slots and compression-store allocations are counted at their
respective mutation points. Cache size is an upper bound on reclaimable cache:
dirty pages cannot yet be dropped. Physical allocator magazines are reported
separately by the allocator statistics interface.

## Volatile memory and pressure

`pagesetSetVolatile` lets a program offer anonymous pages it can reconstruct. After
reclamation, touching a dropped page produces zeroes. When making the pageset
nonvolatile, check `retained` before reusing its contents.

Pressure uses `free + cached` pages relative to total memory. It therefore also
includes dirty cache pages that are not immediately reclaimable. Warning and
critical levels have separate entry and exit thresholds to avoid rapid toggling.
The sweep and fault-time reclamation reevaluate the level.

`systemPressureObject` returns a level-triggered object watched through
`objectWaitAsync`. Notifications mean the level changed; read `systemMemoryInfo`
for its current value. Registrations persist across notifications. The object is
created lazily when first requested.

See [compression.md](compression.md) for anonymous-page compression,
[files.md](../../services/files.md) for cache ownership and pager locking, and
[stats.md](../../services/stats.md) for user-visible reporting. Pressure-aware
cache trimming, victim priorities and swap remain possible extensions.

## Futex keys

A futex queue is named by what backs the word's page rather than by the frame the
page is on: the pageset and byte offset for a mapping others can share, the address
space and user address for memory that is private to one — which includes the image
and entry stack `loadInitialProcess` places outside the reservation system, where
there is no mapping record to ask. Compression, reclamation
and expansion move a page between frames without changing either name, so a waiter
and its waker cannot miss each other, and a freed frame handed out again cannot make
two unrelated words share a queue. No page pin is held.

The word itself is read once, before parking, through the direct map. That read runs
under `AddressSpace::regionLock_` — `AddressSpace::FutexWord` takes it — for the
reason `copyIn` holds it: everything that takes a page out of an address space takes
that lock first. The page must already be present, since producing one takes the same
lock, so [the syscall path](../syscall/futex.cpp) touches the address, locks, and
starts over if reclamation took the page away in between. Waking needs no page at
all, only the key.

Two cases still leave a waiter to its timeout: unmapping the word while a thread is
parked on it, and `vmarAlloc` over a pageset mapping, which renames a shared word as
a private one. Both are the program taking apart memory it is using as a lock.

## What reclaim is tested for

`offersVolatileMemory` covers the case where nothing needs the memory: offering pages
moves them into the cache, and taking the offer back returns them unchanged.
`purgesVolatileUnderPressure` covers the case where something does: it takes every free
page the machine has, and checks that the pressure level rose, that a watcher bound to
the pressure object was told, that the level settled once the memory was given back,
that the offered pageset's pages were taken, and that ordinary memory kept its own.

Fault-time reclaim is not covered. A test that allocates against its own initial
free-page count cannot force it: a background sweep can recover enough memory before
that bound is reached, so the assertion turns on timing rather than on behaviour.
`reclaimUnderPressure` asserted it that way and failed intermittently; the assertion is
gone and the count is reported instead. Reaching the fault path needs control of the
sweep, or another way in.

## Physical memory layout

[init.cpp](init.cpp) builds the page database from the ranges the boot protocol hands
over. `normalizeRanges` page-aligns, sorts, merges and clamps them to what the direct
map can name; `splitRanges` then cuts them at `kRegionBoundaries`.

There is one boundary, at 4 GiB. A device that addresses 32 bits needs memory below it,
and cutting there makes such a request a choice of region rather than a search inside
one -- `pagesetCreateContiguous` and `pagesetCreateScatter` both take an `addressLimit`
served this way, and Device Manager bounds every device DMA pool with it. `takeBlock`
otherwise allocates from the highest region first, so that
low memory stays available for the requests that can only come from there.

The direct map at `kDirectMapBase` covers physical memory with 1 GiB entries in level-4
slot 510, and reaches 512 GiB. Only gigabytes some region touches are mapped: mapping
straight through to the top of RAM covered the whole 32-bit MMIO hole write-back on any
machine with memory above 4 GiB, aliasing the local APIC and the firmware framebuffer,
which their owners map uncached and write-combining. A gigabyte a region only partly
covers is still mapped whole, so an aperture sharing a gigabyte with RAM is still
aliased; ending that needs 2 MiB entries and a level 2 table to hold them, at a point in
boot with no allocator to take one from.

## Physical addresses

Physical addresses are `physaddr_t`, which is 64-bit, and so is `kPageSize` -- a mask
built from a 32-bit page size is `0xfffff000`, which zero-extends against a 64-bit
address and silently renames any frame above 4 GiB as a different, real page. See
`alignDown` in [runtime.h](../include/kernel/runtime.h), which documents the same trap
in the same words, and `frameOf` in [pageset.h](../include/kernel/pageset.h), which had
it. `checkScatter` in [pageset_test.cpp](pageset_test.cpp) is what catches it, and only
on a machine whose memory reaches past 4 GiB.