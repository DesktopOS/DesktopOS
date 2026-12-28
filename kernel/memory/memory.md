# Memory accounting and reclamation

DesktopOS overcommits memory. Reserving address space does not reserve physical
pages; pages are allocated on demand. This permits large, mostly untouched mappings
such as thread stacks, but an allocation can fail when a page is touched.

The kernel responds to shortages by reclaiming memory and, if necessary, terminating
a process. It also reports usage and pressure to user space. There is no swap device
or enforced commit limit.

## Reclamation

[reclaim.cpp](reclaim.cpp) runs a low-priority sweep. When free pages fall below a
fixed low-water mark of one sixteenth of free memory at reclaimer startup, it tries
to recover the shortfall:

1. Free [lazily freed pages](#lazily-freed-memory), which nothing needs.
2. Drop pages of the [file cache](#the-file-cache) while it holds more clean pages than a floor,
   which is the low-water mark again. Beyond the floor it is mostly files read or written once.
3. Compress private anonymous pages and eligible anonymous pagesets, which leave
   out those a [running guest](compression.md#guests) maps, in the order of their
   [bands](#process-bands). Compression is skipped when free pages are below a quarter of
   the sweep's low-water mark.
4. Drop what is left of the shortfall from the file cache, below its floor.

It goes through these up to three times, each taking pages more lately used than the one
before and stopping at fewer free pages; see [Pages in use](#pages-in-use).

Within the floor are the files programs run from, which are read back from the disk as
soon as they are dropped, while a compressed page is restored in microseconds. A machine
therefore runs well with about an eighth of its memory available: the mark free, and as
much again in files. With less, the sweep drops those files as fast as they are read back.
A guest's worker [leaves the host that much](../../services/vms.md#what-the-host-can-spare).

The sweep runs every 250 ms while there is anything for it to do: free pages below
the mark, a [pressure level](#volatile-memory-and-pressure) other than normal, or the
`compress` trace category on, whose counters it writes. Below half the mark it runs every
50 ms. Sweeps that free nothing, because every page is in use, come twice as far apart each
time, up to 4 s, until free pages fall below three quarters of the mark. Otherwise it waits,
so an idle machine with memory to spare never wakes for it. The allocator wakes it when
memory runs short: each time the free count falls, or an allocation is refused, it
checks whether free pages are below what the sweep waits for, or free pages and the cache
below where the level would leave normal. So does withdrawing a volatile offer, which
takes pages out of the cache without freeing any. Each wakes the sweep through a
deferred call, since the allocator may run under the scheduler's locks. After a wake the sweep
runs at its interval at least once before it waits again, so allocations that keep
crossing the mark wake it no more often than the interval.

The fault path in [address_space.cpp](address_space.cpp) differs: after allocation
failure it frees lazily freed pages and reclaims, and retries, for as long as that frees
any (`reclaimForAllocation`), then ends a process once. It does not compress. Of the file
cache it takes pages not in use, then those seldom used, then any, and examines at most 8192
pages for each of the first two. Both run after releasing the region lock because they can
acquire locks in other address spaces.

A system call that runs out of memory fails with `kNoMemory`, since it cannot be tried
again part way, and some callers have nothing to fall back on: a page the filesystem
could not supply ends the program waiting for it. Faults leave free memory at the
[reserve](#the-reserve), where every such call would fail, so the dispatcher reclaims
before a call runs (`makeRoom`) while fewer than 2 MB of free pages lie over the
reserve. `pagesetWrite` and `pagerCollectPages`, which take a page for each they write,
also reclaim and retry as a fault does. None of them ends a process.

`Process::largest()` selects a running user process by what ending it would free: its
private, page-table and [charged pageset](#pageset-charges) pages, plus the storage
its compressed pages occupy (its own and its pagesets') and its
[kernel memory charge](#kernel-memory-charges). Lazily freed pages are not counted, since
the fault freed them before asking. The faulting thread waits for victim
teardown with a bounded timeout unless it selected itself. A failure after these
attempts propagates to the fault handler. The ranking is tested by
[largest_test.cpp](../process/largest_test.cpp) rather than from user space, which
would require exhausting memory.

**Essential processes are never chosen**, whatever they hold: the Loader, which the
kernel starts essential, and the services whose manifests say `essential`, which the
Loader marks with `processSetEssential` before their first thread. Ending one would
restart the machine rather than make room (see
[When a service ends](../../library/loader.md#when-a-service-ends)). Of the rest it
chooses from the lowest [band](#process-bands) first, and the largest within it, so a
program a person is using is ended only when nothing in a lower band holds memory. A
process holding nothing is never chosen.

A fault taken by a process that is already exiting does not trigger a kill. The
process will not use the recovered memory, and `Process::largest()` skips it, so a
kill from its fault would end an unrelated process (typically a service, since the
runaway process is already exiting).

## The file cache

`reclaimPages` in [reclaim.cpp](reclaim.cpp) drops clean pages of pager-backed pagesets,
and of [volatile](#volatile-memory-and-pressure) ones, which count as cache too. Dirty file
pages remain resident until the pager collects them. It takes them in this order:

1. Memory programs offered as volatile, which they allowed to be taken.
2. Files nothing has mapped for 10 s, which no program has open: `read()` copies from a mapping
   too. The programs a script runs over and over are mapped only while each runs.
3. The files holding the most, brought level with each other (`cacheLevel`): the largest gives
   up pages until it holds no more than the next, then both do, until enough are free.
4. Any file, where dirty pages left those steps short.

Of two ranked the same in the first two, the one taken from longest ago goes first, and within
a file a cursor resumes where the last sweep stopped. In the last two, pages
[in use](#pages-in-use) are passed over while there is enough else to take.

A file read or written once from end to end, such as one being copied or a guest's disk, soon
holds more than any program or library, so it pays for the shortage it makes.

On the Core i9-9980XE under KVM (`tools/drive.py start x86_64 --memory 4G`, December 21, 2026),
with six programs in Linux each writing 300 MB files and checking them while a seventh used
700 MB, a 10 s `sample -c sample,sched,pager` found no process waiting 5 ms for a page and the
sweep using 4% of a processor, and nothing was compressed.

`reclaimSelfTest` ([reclaim_test.cpp](reclaim_test.cpp)) checks the level at boot in a test
build. Nothing tests the order against real files.

## Pages in use

A processor records that it used a page by setting a bit in the page's table entry: the
accessed bit on x86_64, and the access flag on an aarch64 processor that sets it itself
(FEAT_HAFDBS). The sweep reads and clears that bit (`Pte::takeAccessed`) as it passes a page it
could take, so a page whose bit is clear at the next pass was not used in between. Nothing else
looks for pages in use: there is no thread for it and no list of pages by age, and a machine
with memory to spare never reads a bit.

- **No TLB invalidation.** Clearing a bit leaves cached translations alone. A page used only
  through a translation the TLB holds sets no bit until the TLB lets go of it, so it can be taken
  for unused. The next use of a page whose bit was cleared costs the processor a write to the entry.
- **aarch64 without FEAT_HAFDBS.** The first use of a page whose flag is clear would fault, so the
  flags are left set. The sweep then has one stage, which takes any page up to the mark.
- **Guests.** A guest's entries are never read, since Intel's hold the memory type in that bit. A
  file page a guest maps counts as unused by the guest.

### Stages

Each sweep runs these in turn, and each works only while fewer pages are free than it is for:

| Stage | Takes | Up to |
| --- | --- | --- |
| Rested | Pages unused for a while | The mark |
| Unused | Pages unused since they were last passed, at least 1 s ago | 3/4 of the mark |
| Any | Files' pages seldom used, any anonymous page, then any file's | 1/2 of the mark |

A while is 5 s for a program whose [band](#process-bands) is background or long hidden, 15 s
for any other and 2 s for files. So a shortage is met from memory nobody uses, whichever kind it
is, before it costs a program anything, and the last half of the mark is kept however busy
the programs are.

- **A program that has not run for that long** has used none of its pages, so all of them can go
  and their bits are not read.
- **One that has** is walked no more often than that, and gives up the pages the walk finds
  unused. Its walks go on while the file cache alone meets the shortage, taking nothing, so which
  of its pages are in use is known by the time some are wanted.

### Files

A page read once and a page of a program look alike at first. Two bits in a file page's slot
count the passes that found it used (`Pageset::keepsInUse`):

- A page used since the last pass stays for one more. If it was not used again, it goes.
- A page found used on two passes, or on one if it is part of a program's image, is in regular
  use. It stays for up to 20 s after its last use, while its count goes down one every 10 s.
- A page read back within 10 s of being dropped was in use, so it returns as one in regular use.
  This is also what limits it: only the last 65,536 pages dropped are remembered, so a file read
  over and over that is far larger than memory does not hold on to its pages.
- A file whose last pass found more than seven eighths of its pages in regular use is left alone
  for 5 s.

### What it costs and saves

On the Core i9-9980XE under KVM (`tools/drive.py start x86_64 --memory 2G`, or `3G` in the last
row, December 23, 2026), against a sweep without stages or accessed bits, each pair of machines
run side by side. A program touched 60 MB of its own memory
and 80 MB of a mapped file once a second. The times are what those touches took over 28 s, or 46 s
in the last row. Quick returns are pages wanted back within 10 s of being taken.

| Beside it | Touches, ms | Quick decompressions | Quick refetches |
| --- | --- | --- | --- |
| 1.5 GB filled and left, of 2 GB | 528 → 90 | 16,709 → 698 | 461 → 30 |
| 1.3 GB, and a file read at 60 MB/s | 980 → 60 | 20 → 458 | 804 → 70 |
| 1.1 GB, and a file written at 60 MB/s | 777 → 63 | 12 → 104 | 921 → 115 |
| 1.1 GB, and a 1 GB file read over and over | 216 → 233 | 0 → 1,635 | 1,200 → 15,677 |
| Seven Chromium tabs, 1.1 GB in Linux and 500 MB, of 3 GB | 52 → 52 | 4,455 → 519 | 3,031 → 236 |

In the fourth row the file is read again every second or two, so its pages count as in use, and
900 MB of memory untouched for 15 s is compressed to keep them.

A pass of 262,144 entries, the most one stage examines, took 6 to 12 ms. A page whose bit was
cleared took 0.3 to 0.4 µs more to use next, so a program going through all of 60 MB again
spent 5 ms on it.

`pagesInUseSelfTest` ([use_test.cpp](use_test.cpp)) checks at boot in a test build what a pass
takes and leaves of private memory, an anonymous pageset and a file. The suite's
`leavesPagesInUse` holds a simulated shortage on x86_64 and checks that the pages it uses are not
compressed while those beside them are.

## Process bands

A process's band says how much the person at the computer is using it. From the most
used: focused, visible, background and long hidden
([process.h](../../common-include/base/system/process.h)). Three services give bands
with `processSetBand`, each as its own source, and a process ranks by the highest any
source gave it:

| Source | Band |
| --- | --- |
| Compositor | Focused for the program with the keyboard focus, visible for one showing a window, background for one whose windows are all hidden, long hidden once none has shown for five minutes ([windows.md](../../services/windows.md#program-bands)) |
| Audio | Visible while the program plays sound, and for five seconds after ([audio.md](../../services/audio.md#keeping-the-machine-awake)) |
| Power | Visible while a hold of the program's is in effect ([power.md](../../services/power.md#holding-the-machine-awake)) |

A process no source ranks, such as a service or a program with no windows, comes
between background and visible: it may be doing something a person relies on that
none of the three can see. Each source ranks the process its connection is
[charged to](#charging-a-services-clients), so a program's other processes, such as
Chromium's renderers, have no band. The call needs the `rank-processes` system right,
which only those three services' manifests declare. `processList` reports each
process's band. A source that restarts does not take back the bands it gave before,
and they stay until the process ends or the source gives it another.

The scheduler records when each process last ran: a switch away from one of its
threads stamps its address space, to within 100 ms (`AddressSpace::ran`). A process
running on a processor when the sweep starts counts as running then.

The [compression sweep](compression.md#restoration-and-selection) orders what it takes
by both: the lowest band first, and within a band what ran longest ago, so a
background program untouched for an hour is compressed before one hidden a minute ago.
A pageset ranks by the highest band of the address spaces mapping it and the latest
any of them ran; a guest's memory ranks as a process with no band, which ran when a
processor last entered it, and a pageset nothing maps as a process with no band that
has never run. A process's own memory goes before a pageset ranked the same. The
[out-of-memory kill](#reclamation) chooses by band too.

[bands.h](../../services/compositor/bands.h) is the compositor's policy, tested on the
build machine as `program bands`. The kernel's victim selection is tested by
[largest_test.cpp](../process/largest_test.cpp). The suite's `useProcessBands` checks
the call's refusals and that its own window's focus ranks it focused, and
`usePowerHolds` that a machine hold ranks it visible. Nothing tests the order the sweep
compresses in.

## Per-process limits

`AddressSpace::setPageLimit` bounds the memory an address space may own, counted as
`ownedPages()`: private, compressed and page-table pages, and the resident and
compressed pages of the [pagesets charged to it](#pageset-charges). That is what ending
the process would free, nearly the figure `Process::largest()` ranks by (which counts
compressed pages by the store they occupy). Lazily freed pages are not owned: a shortage
takes them first, and a write that takes one back counts it again. Zero, the default,
means no limit.

The limit is enforced at fault time, and only for threads running in that address
space. A process at or over its limit is ended at its next fault by
`endOverLimitProcess` in [reclaim.cpp](reclaim.cpp), which opens the same reserve
region as an out-of-memory kill.

Nothing reclaims to bring a process under its limit, and lowering the limit below
current usage frees nothing; the process is ended at its next fault. Ending the
process rather than refusing the allocation means the limit does not depend on the
program handling allocation failure.

`processSetLimit` with `ProcessLimit::kPages` is the system call, requiring
`ProcessRights::kTerminate`, since it can end the process. A process may lower its own
limits but not raise or remove them; only another process holding `kTerminate` can.
Every process holds a handle to itself with every right, so without that rule a limit
would only be advice. The test suite's `endsAProcessOverItsLimit` uses it:
the child limits itself and exceeds the limit, exercising the same teardown as an
out-of-memory kill without exhausting the machine's memory. It runs the child twice,
once growing private memory and once growing a pageset it created.

The Loader sets the limit before a program starts when its launch carries a memory ceiling
([restricted launch](../../library/loader.md#restricted-launch)), as the helpers that parse
untrusted files are started.

A process is only ended at its own faults, so pages another process produces in a
pageset charged to it count at its next fault, not at theirs.

## Pageset charges

A pageset's memory is charged to one `MemoryAccount`
([account.h](../include/kernel/account.h)), which each user address space owns.
Anonymous pagesets and device memory (`deviceAllocate`'s contiguous and scattered
pagesets) are charged, since their pages come from the allocator and a program decides
how many there are. Physical pagesets hold no
allocated memory, and pager-backed pages are the file cache, which reclamation takes
back on its own; neither is charged. A pager's anonymous staging pageset is charged,
and a page it supplies leaves the charge as its frame moves to the file.

The charge is every frame the pageset holds, including one being compressed, plus its
compressed pages and the store bytes they occupy. `Pageset::writeSlot` sees every
change and applies it to the pageset's own totals and its account's; a contiguous
block is counted whole at creation. Offered volatile pages stay charged until they are
reclaimed. The slot table is kernel memory and not part of this charge; see
[Pageset slot tables](#pageset-slot-tables).

The process that creates a pageset pays for it, whoever maps or touches it, until it
passes the charge on with `pagesetCharge`. Only the paying process may do so, and only to
a process whose handle carries `ProcessRights::kCharge`, which that process gives out to
agree to pay. The Loader charges each process it builds for the pagesets it makes for it:
writable segments, segment tail pages, the module table, TLS descriptor arguments and the
initial stack. A file's reference copy, the writable segments every process placing the file
at its base shares, is charged to the first of them, and moves with the rule below
([shared relocated copies](../../library/address-randomization.md#shared-relocated-copies)).

### Charging a service's clients

Every connection the Loader makes to a service carries a payer: the caller's process, by a
handle with only `kCharge`, `kDuplicate` and `kTransfer`, in `Provider.connect`
([service_registry.capnp](../../services/loader/service_registry.capnp)). A caller cannot
choose it, and the Loader's own connections have none. A service charges the bulk memory it
makes for a connection to it, with `pagesetCharge` before the client is given the pages,
so the program that asked for the memory is what its page limit and the out-of-memory
killer count it against:

| Service | Charged to the connection's payer |
|---|---|
| Compositor | each window buffer, and its dialogs' and popups' ([windows.md](../../services/windows.md)), passing on the charge for one the GPU driver allocated in system memory |
| Network | each socket's rings, and an accepted connection's to the listener's payer ([network.md](../../services/network.md#sockets)) |
| Audio | each stream's sample pool ([audio.md](../../services/audio.md)) |
| TmpFs | each file in `/tmp`, through Vfs, which passes the payer of the connection a mount is for with `FileSystem.mount` ([files.md](../../services/files.md#temporary-files)) |
| AMD GPU driver | each GPU context's buffers in system memory, through the Device Manager, which passes the payer of the connection it opens a device for with `DeviceProvider.connect` ([drivers/gpu.md](../../drivers/gpu.md#each-contexts-memory)) |

Only pagesets that grow with what the client asks for are charged this way. What a service
keeps in its own heap for a connection stays the service's: a heap per connection would cost
more than the out-of-memory killer's better aim saves. A connection's payer is whoever opened
it, so a channel handed to another program goes on charging the opener: a file a shell
creates for `cmd > /tmp/out` is the shell's, however much `cmd` writes to it.

Device Manager DMA pools stay the Device Manager's: a driver's manifest sizes its pool, a few
megabytes at most, and the Device Manager is the driver's client rather than the other way
round.

### When the payer exits

When that process exits, `Process::teardown` closes its account after releasing its
handles and address space, so what remains charged there is mapped elsewhere or held
by a handle. Each such pageset moves to the account of its oldest surviving mapping:
the first reservation in its mapping list whose address space's account is still
open. A reservation keeps its mapping record until it is destroyed, so this can be an
address space that mapped the pageset and still holds the reservation. With no such
mapping it goes back to the process that last passed its charge on with
`pagesetCharge`, if that one is still running: a service that charged a client for a
file in `/tmp` pays for it again once the client is gone and nothing else maps it,
since the service still holds it. With neither, the pageset is unattributed: counted
system-wide as `unattributedPages` and against nobody's limit. `vmarMap` charges an unattributed pageset to the address
space it maps it into, so pages produced through a mapping are always charged to
someone. Producing pages without a mapping (`pagerCollect` into an unattributed
staging pageset) leaves them unattributed.

Ending a process does not free a pageset another process maps, so ranking by charge
can choose a process whose death only moves its charge; the next kill then finds the
new payer. The usual holders let go once the payer ends. TmpFs does not: ending the
program that filled `/tmp` frees the files it held open with no name, and gives the
named ones back to TmpFs, which the next kill finds.

One `ChargeLock` (in [account.cpp](account.cpp)) guards every account's list and every
pageset's choice of account. It is outside a pageset's `mappingsLock_` and `pagesLock_`
and inside an address space's `regionLock_`, and is taken only when a pageset is
created, destroyed, moved or mapped, never on a fault.
`checkCharges` in [pageset_test.cpp](pageset_test.cpp) covers counting, closing, adoption
and the return to a lender; `chargesPagesetsToTheirCreator` in the suite covers a process's
own figures, and `chargesPagesetsToAnotherProcess` covers `pagesetCharge` and the charge
returning to the oldest surviving mapper, and to the process that passed it on when nothing
maps it.

## Pageset slot tables

Every pageset but a fixed one keeps one eight-byte slot per page, saying whether the
page is unclaimed, claimed and empty, present (its frame and flags), pending or
compressed. The slots are a sparse table built like a page table
([slot_table.h](../include/kernel/slot_table.h)): nodes of 512 entries, each a page
from the allocator, reached through the direct map. An entry above the leaves holds
either a node or one non-page state standing for every page it covers. A table is as
tall as its size needs, up to six levels; a one-page pageset's table is just its root.

So what a pageset costs follows what it holds rather than its size, and a pageset has
no size limit of its own:

- A new pageset has no nodes. Claiming a range (`pagesetAlloc`) or growing
  (`pagesetResize`) changes whole spans in single entries, and needs at most a path of
  nodes to each end of the range, or a node per level gained.
- A present page needs a leaf, which covers 2 MB, so pages near each other share one;
  pages a leaf or more apart cost a leaf each, plus the nodes above. A pageset that is a
  guest's memory is filled a leaf at a time where it can be, with 2 MB of contiguous pages
  ([large pages](../guests.md#large-pages)).
- A node whose entries all return to claimed and empty is freed, and its parent may
  follow, so a pager's table shrinks back as reclaim empties its cache. A leaf holding
  unclaimed slots stays until those change or the pageset goes.
- Sweeps, discards, grants and detaching skip spans in one step, so they cost what the
  table holds.

Nodes are taken under `pagesLock_`, as a produced page is, and only when a slot needs
an entry of its own: claiming, producing, requesting or supplying a page.
Each such call throws `OutOfMemoryException` with no slot changed if it cannot get
one. Nodes are counted as `KernelUse::kTables`, and charged as kernel bytes to the
pageset's payer (moving with its pages, [below](#kernel-memory-charges)); a pager's
pageset's table, like its pages, is charged to nobody. `slotTableSelfTest` covers the
table itself, and `checkLarge` in [pageset_test.cpp](pageset_test.cpp) and the 64 TB
pagesets in [pager_test.cpp](pager_test.cpp) and the suite's `usePagesets` and
`usePager` cover pagesets far larger than memory.

## Kernel memory charges

Kernel memory a process causes is charged to its `MemoryAccount` as a byte count,
`kernelBytes`, held in a `KernelCharge` ([account.h](../include/kernel/account.h)) inside
whatever it pays for and released with it:

| Charged | To | For |
|---|---|---|
| A queued channel message | The writer, until it is read or destroyed | The record, its payload and its handles |
| A binding (`objectWaitAsync`) | The process making it | The `Observer` |
| A pageset | Its payer, moving with its pages | The object, and its [slot table](#pageset-slot-tables) as it grows |
| A pager's pageset | The pager | The object; its pages are the file cache, and its slot table is charged to nobody |
| A thread | The process it runs in | The object and its kernel stack |
| A reservation | The address space reserved in | The `Vmar`, and a node for each span of its table and its entry in the address space's |
| A channel, event pair, timer or port | The creator | The objects, and a port's packet ring |
| An empty process (`processCreate`) | The creator | The process, its address space and top-level table |
| A [guest](../guests.md) | The payer its creator names | The objects, and its page tables as they grow |
| A guest's processor | The creator | The object and its pages |
| A handle table's growth | The process holding the handles | Each chunk of entries; the table never shrinks |

The sizes are estimates: the object and what it allocates up front, not a count of
heap bytes. A process's page tables are counted as table pages, not here. A pageset's
slot table is charged without checking the limit as it grows, since a page fault cannot
be refused for it. A guest's tables are too, but a guest's access can be refused, and is
once its payer is over the limit. What a process created stays charged to it while
others hold it; after it exits the account is closed and the charge counts against
nothing.

Each account starts with a kernel limit of a sixteenth of the machine's memory, and
no less than 16 MB (`defaultKernelLimit`). A call that would pass it fails with
`kNoMemory` and creates, queues or binds nothing. A system call can report failure,
unlike a page fault, so the kernel limit refuses rather than ends the process. A
channel write over the writer's limit is `kNoMemory`, distinct from `kNotReady`, which
says the reader has fallen behind. `processSetLimit` with `ProcessLimit::kKernelBytes`
changes the limit under the same rules as the page limit. The limit holds exactly
against concurrent charges (a compare-and-swap), except for growth and moves, which
are not checked.

This bounds what one process can make the kernel hold through the paths above, and
with it how many handles a process can hold: a handle's slot is 32 bits wide, so
the limit is reached long before the encoding's (see
[handle_table.h](../include/kernel/handle_table.h)). Objects a process receives stay
charged to their creators; only the table entries holding them are charged to the
receiver. A call whose new handle would grow the table past the limit fails with
`kNoMemory`. `limitsKernelMemory` in the suite has a child
lower its limit and checks that unread messages are refused at it, that reading one
lets the next write through, that a terabyte pageset, all of it claimed, fits within
the limit, that duplicating a handle is refused once the table's growth reaches it,
and that the child cannot raise the limit again.

At the end of an aarch64 test suite run (`tools/run.py test aarch64 --headless`, 1 GB
guest, so a 64 MB default limit; 2026-10-09) the largest charges were the TestSuite
itself at 2.9 MB and DesktopFs at 0.5 MB, with every other process under 0.25 MB.
Against a kernel without these charges, in the same configuration, the RPC
benchmark's 64-byte round trip had a median of 214 us against 210 us, within the
spread of one run's batches (201-216 and 200-227 us). Its 16 KB round trip took 309
us against 299 us, and those batches did not overlap (304-314 and 297-304 us), so a
cost of about 3% is possible there. One run of each.

## Simulating a shortage

Shortage decisions read one number: free pages for the sweep, and free pages plus
the cache for the pressure level. `setSimulatedShortage` in [reclaim.cpp](reclaim.cpp)
subtracts a count from that number wherever it is read. Compression, reclamation and
the pressure level then behave as under a real shortage, but no allocation is refused.

This is for tests. Actually exhausting memory makes allocations fail in every process
at once, including code not hardened for it, so a failure is as likely to be a service
crashing as a reclamation bug. `purgesVolatileUnderPressure` uses it. The
out-of-memory kill path cannot be reached this way, since it requires an allocation
that actually failed; `endsAProcessOverItsLimit` covers that teardown instead.

`systemSimulateShortage` is the system call. Only test builds implement it; production
kernels return `kNoCall`. It is declared in both so later call numbers do not shift.

## The reserve

[reserve.cpp](reserve.cpp) keeps `kReservedPages` (4 MB, in
[physical.cpp](physical.cpp)) back from ordinary allocation. Only a thread inside a
`MemoryReserve::Region` may take those pages; every other request fails once free
memory reaches the reserve.

Freeing memory can require allocation. A destructor may need a list node or a new slab
before it can free a gigabyte, a wait needs a wait block, and `Process::exit` takes a
snapshot of the thread list. An out-of-memory kill only happens after an allocation has
already failed, so these allocations happen when memory is exhausted. A failure there
throws out of a destructor, and `Object::close` (an `intrusive_ptr` going out of scope)
would reach `std::terminate`.

Regions are opened by paths that free more than they allocate: `Object::close` around
the delete, `Process::teardown`, `Thread::terminateSelf`, the reaper's loop,
`killLargestProcess` and `reclaimPages`. They nest, and belong to the thread rather
than the processor.

Throwing allocates too: an exception comes from the kernel heap, which may need a slab for
it. So the heap takes its pages by functions that return null rather than throw
(`tryAllocatePool`, `tryAllocatePages`), since one that threw would be called again for its
own exception without end, and `allocatePages` throws from inside a region. When the heap
has nothing even so, libc++abi takes the exception from a pool of 512 bytes, and the kernel
ends when that is full.

The threshold is approximate by up to one magazine per processor, since pages already
in a magazine are handed out without checking it. Refilling a magazine never uses the
reserve, so the overshoot is bounded by what the magazines held when the threshold was
crossed.

## Accounting

| Count | Meaning |
|---|---|
| Resident pages | Pages mapped into an address space, except lazily freed ones; shared pages count in each mapper |
| Private pages | Resident pages owned by that address space, including copy-on-write copies |
| Compressed pages/bytes | Logical pages held compressed and their charged store occupancy |
| Lazily freed pages | Pages an address space [lazily freed](#lazily-freed-memory) and still holds; also kept system-wide |
| Pageset pages | Resident and compressed pages of the pagesets charged to a process's account |
| Owned pages | Private, compressed, table and pageset pages: what a page limit counts |
| Kernel bytes | An estimate of the kernel memory held on a process's behalf; see above |
| Kernel pages | Pages the kernel holds for itself, per `KernelUse`: heap, stacks, kernel page tables and pageset slot tables, device tables |
| Reserved pages | Pages taken at boot and never freed: the kernel image, page database and boot archive |
| Cached pages | Resident pager-backed pages, including dirty pages |
| Dirty pages | Cached pages written since their pager last collected them, which only collecting them makes reclaimable |
| Store pages | Physical pages allocated to compressed storage |

Mapping and release operations report actual changes, including page-table pages.
`AddressSpace` owns the counters because a VMAR can be accessed through handles in
other processes. A copy-on-write fault increases private usage without increasing
resident usage. Releasing a compressed entry frees its store block without
subtracting a resident page again.

Kernel commits, cache slots and compression-store allocations are counted at their
respective mutation points. Pool commits name their `KernelUse`
([memory.h](../include/kernel/memory.h)), which the matching release names again;
pages the kernel takes from the allocator directly, for its page tables, pageset slot
tables and device tables, are counted with `countKernelPages` where they are taken. The kernel heap
also reports the bytes allocated from it (`heapBytesInUse`, from its per-class
allocation and free counts), so its slack shows. Physical allocator magazines
are reported separately by the allocator statistics interface.

## Volatile memory and pressure

`pagesetSetVolatile` lets a program offer anonymous pages it can reconstruct. After
reclamation, touching a dropped page produces zeroes. When making the pageset
nonvolatile, check `retained` before reusing its contents.

`pagesetDiscard` is the owner's version for contents it no longer wants at all: it
frees a range's pages at once, compressed ones included, and the range reads as
zeroes, for an in-memory file that shrinks; see
[temporary files](../../services/files.md#temporary-files). The freed pages leave the
pageset's [charge](#pageset-charges) at once.

`pagesetPresence` says which of a range's pages hold contents: a bit for each page in memory or
compressed. The rest read as zeroes, or come from the pager. A program that saves an anonymous
pageset, such as a guest's memory, reads only those pages. A page can be added or taken as soon as
the call returns. `objectInfo` says how many pages of an anonymous pageset are in memory and how many
are compressed, at no cost for its size.

Pressure uses free pages, clean cached pages and
[lazily freed](#lazily-freed-memory) pages relative to total memory. Dirty pages are left
out, since they cannot be taken back until their file system has written them; how many
there may be is [bounded there](../../services/files.md#holding-writers-back). Programs
read the sum as `SystemMemoryInfo.availablePages`. Warning and critical levels have
separate entry and exit thresholds to avoid rapid toggling. The sweep and fault-time
reclamation reevaluate the level.

`systemPressureObject` returns an object whose signals are the level: exactly one
of `kSignalPressureNormal`, `kSignalPressureWarning` and `kSignalPressureCritical`.
A watcher of every change binds all three with `kWaitEdge`: the binding persists,
reports each level entered, and reports nothing while the level stays put or for
the level it was bound at. A packet's observed signals hold the level when it was
queued. A change while a packet is still queued adds no second packet, since the
read that follows the queued one sees it; a change after the packet is taken
queues a new one. See [signals.md](../object/signals.md). The object is created
lazily when first requested.

See [compression.md](compression.md) for anonymous-page compression,
[files.md](../../services/files.md) for cache ownership and pager locking, and
[stats.md](../../services/stats.md) for user-visible reporting. Pressure-aware
cache trimming, victim priorities and swap are possible extensions.

## Lazily freed memory

`vmarLazyFree` ([vmar.h](../../common-include/base/system/vmar.h)) gives back anonymous
memory a program may soon use again: madvise's `MADV_FREE`, and the purge of the C library's
heap ([library/README.md](../../library/README.md#allocation)). Each resident page in the
range keeps its frame and contents behind an entry the processor cannot use
(`Pte::Type::kProtected`), marked lazily freed (`Pte::lazy`), and the range's translations
are invalidated. Compressed pages in the range are freed outright. Nothing else is freed or
zeroed until memory runs short:

- The pages leave the address space's resident, private and owned counts at once, and are
  counted as lazily freed instead, per process and system-wide (`lazyPages` in
  `ProcessMemoryInfo` and `SystemMemoryInfo`). The pressure level counts them as available,
  as it does the cache. Linux keeps `MADV_FREE` pages in a process's resident count until
  they are taken; these leave it at once, as macOS's `MADV_FREE_REUSABLE` pages do, so a
  process's figures show what it uses.
- The first read or fetch faults and shows the page (`showLazyUserPage`): the entry becomes
  present and read-only and stays lazily freed, so later reads see what the page held
  without faulting, or zeroes once the kernel has taken it.
- A write faults and takes the page back as it is (`takeBackLazyUserPage`): it returns to
  the resident and private counts with its contents, so memory reused before anything
  needed it costs one fault per page rather than a zeroed page. A debugger's write through
  `processWriteMemory` takes it back the same way first.
- A shortage frees lazily freed pages before anything else: the sweep before compressing
  (`dropLazyPages` in [reclaim.cpp](reclaim.cpp)), and a fault short of memory before it
  reclaims. Each entry is removed and its frame freed once no processor can still reach it,
  so the next touch produces a zero page.

Taking back a page no read has shown makes an invalid entry valid, which needs no TLB
maintenance. Taking back a shown page only adds write access, but the processor that
faulted may still hold the read-only translation and fault again on aarch64, so it drops
its own (`dropStaleTranslation`, a TLBI that waits for no other processor); x86-64 drops a
translation when it faults through it. Another processor holding the read-only
translation faults on its next write, finds the entry allowing it, and drops its own the
same way. A valid read-only entry would let reads go on without faulting, but then every
take-back would have to invalidate the translation the faulting processor holds. With
`tools/run.py test aarch64 --headless --tests measureHeapChurn --command-line measure=heap`
under HVF on an M4 Mac mini (one run, 2026-12-04), writing 16 MB back took 722 µs from
invalid entries, 2310 µs from read-only ones each invalidated on every processor, and
1408 µs for 16 MB decommitted and faulted in as zero pages.

The mark survives `vmarProtect`: a lazily freed page stays invalid whatever protection
its range is given, and a shown one is made invalid again, so its first access still
faults.
Releasing or decommitting a range frees its lazily freed pages with the rest and stops
counting them. Only anonymous memory can be lazily freed: a copy-on-write span's copied
page, once taken, would show the pageset's page again rather than zero, and a pageset's
pages are not the address space's to give up, so a range holding either is `kInvalid`.

The sweep visits only address spaces with lazily freed pages, resuming from a cursor
kept in each, and frees at most 256 pages per hold of the region lock. It walks the
anonymous spans' tables, so its cost follows what those spans have mapped rather than
how many of their pages are lazily freed; `Vmar::compressSome` skips the marked pages.

A write another thread makes through a stale writable translation before `vmarLazyFree`
has finished invalidating is lost if the page is taken. Only a write to memory the
program is freeing can race this way.

`freesMemoryLazily` in the suite covers the counts, the contents kept, a write taking a
page back, a protection change in between, releasing, the refusals, and the sweep taking
the rest under a simulated shortage. `measureHeapChurn` (`measure=heap`, see
[commandline.md](../../library/commandline.md)) times freeing and reusing memory lazily
against decommitting it, and the C library's heap under each purge.

## Address space tags

A processor's cached user translations are tagged with the address space they belong to, so
loading another address space leaves them in place and returning to the first finds them.
Kernel translations are global and belong to every address space. Each address space carries
its tag with the root of its tables (`UserTables` in
[user_tables.h](../include/kernel/user_tables.h)), and `switchAddressSpace` and everything
that invalidates user translations takes both. The two architectures tag differently, because
they invalidate on other processors differently.

**x86-64** has process-context identifiers (PCIDs), which are each processor's own. A processor
uses up to 16 ([arch/tlb.h](../arch/x86_64/include/arch/tlb.h)): zero for the system address
space, and the rest for those it loaded most recently. An address space has an ID that is never
reused, and a generation that counts the invalidations made of it. For each PCID a processor
records the ID it was given to and the generation its translations reflect, and loading an
address space keeps them only if both match.

An invalidation changes the entries, counts itself in the generation, and then interrupts only
the processors running the address space. A processor names the address space it is loading in
its control block before it reads the generation, so one that is not interrupted finds the new
count when it next loads the address space, and drops what it holds. An interrupted processor
invalidates the pages asked for if it has seen every earlier invalidation, and otherwise
everything under the PCID. No processor is interrupted over an address space it only used to
run, so an idle one is left asleep.

PCIDs are left off where the processor has none, and on the Intel models whose `invlpg` can
leave a global translation in place while they are on (`missesGlobalTranslations` in
[init.cpp](../arch/x86_64/init.cpp)). Every address space then has PCID zero and loading one
keeps nothing.

**aarch64** has address space identifiers (ASIDs), which are the machine's, since `TLBI` reaches
every processor by ASID. An address space is given one when it is first loaded and keeps it
until they run out, which the 16 bits most processors have make rare, and 8 bits less so.
Running out starts a new generation of them (`AsidAllocator` in
[arch/tlb.h](../arch/aarch64/include/arch/tlb.h)): an address space that a processor is running
keeps its ASID, every other needs a new one when it is next loaded, and each processor
invalidates its whole TLB before loading one of the new generation. Loading an address space
whose ASID is of the current generation takes no lock. User invalidations name the ASID, so they
leave other address spaces' translations alone, and are skipped for an address space never
loaded.

A destroyed address space's translations are not invalidated. Its ID or ASID reaches no other
address space before the processor holding them drops them.

`tlbtags=N` on the [boot command line](../../library/commandline.md) limits how many tags are
used, for asking whether a fault needs them. On x86-64 it is the PCIDs of each processor, and
fewer than 2 leaves them off. On aarch64 it is the machine's ASIDs, which are never fewer than
one more than its processors, so a small number makes them run out constantly. In every build
the boot log has a line starting `Address space tags:` that gives the number, or says `off`.

With `tools/run.py test aarch64 --headless --tests launch-benchmark,RPC-benchmark` under HVF on
an M4 Mac mini (2026-12-06, the median of three boots' medians), a 64-byte round trip between
two processes took 6.7 µs from an executor client and 5.4 µs from a blocking one, against 9.9 µs
and 8.1 µs with the TLB invalidated at every switch. One of 16 KB took 16.3 µs and 14.7 µs,
against 17.7 µs and 18.3 µs. Process launches varied too much to compare.

The bookkeeping is tested on the build machine against a model of each processor's TLB
([PCIDs](../arch/x86_64/tlb_test.cpp), [ASIDs](../arch/aarch64/tlb_test.cpp)). The system suite
has run on aarch64 under HVF with every ASID and with `tlbtags=8`. On x86-64 it
runs with PCIDs under KVM, where the host's processor has them, and has passed with 16 and, with
`tlbtags=2`, the fewest. QEMU's TCG emulates none, so a run under it covers only their being off.

## User memory

The kernel reads and writes a process's memory through the direct map rather than
through the process's pointers, so a bad pointer fails a check instead of faulting in
kernel mode, which would panic. An access by a process's own address faults even where
the page is mapped, since the kernel runs with SMAP or Privileged Access Never where the
processor has it ([hardening.md](../../hardening.md#the-kernel-and-user-memory)). The direct map is writable and reaches every frame of
RAM, so the user entry's permissions do nothing for such an access; the kernel applies
them itself.

A system call reaches user memory only with `AddressSpace::copyOut` (from the process)
and `AddressSpace::copyIn` (to it). Each takes whatever pointer the call was given and
checks it as part of the copy, holding `AddressSpace::regionLock_`, which everything that
unmaps, protects, replaces or reclaims a page also takes:

- The range lies in the user half, so a kernel address is refused before any table is
  walked.
- Every page's entry is present and the process's, and for `copyIn` writable. A
  copy-on-write page, or a file cache page awaiting write approval, is not writable
  until a fault has copied or approved it, so a copy never writes a frame shared with
  other processes.
- Every frame is memory the page database knows. A process can map device memory,
  which the direct map does not reach, so a copy to or from it fails.

If a page fails, nothing is copied. The copy releases the lock, produces the range with
`AddressSpace::touch` as the process's own access would, which takes a copy-on-write or
pager fault and refuses an access the process may not make, and tries again a bounded
number of times. Then `copyOut` returns false and `copyIn` throws
`AccessViolationException`, which reaches user mode as `kFault`.

Because the check is part of the copy, a call that blocks between reading its arguments
and writing its result, as `channelCall` does, cannot be made to write through a mapping
changed while it waited. `isWritable` and `isReadable` in
[syscall.h](../include/kernel/syscall.h) check a pointer earlier, only so a call fails
before side effects it cannot undo.

Other accesses to user memory:

- `processReadMemory` and `processWriteMemory` reach another process's memory with the
  same checks, except that a write reaches a page the process may not write once
  `Vmar::makePrivate` has given it a private copy.
- `AddressSpace::allocate` writes the image of the process the kernel starts itself into
  pages it has just mapped, read-only ones included.
- `cacheWriteback` and `cacheInvalidate` act on the process's own addresses, since a GPU
  buffer can be device memory. Each page's entry is checked and held in place by the
  lock while its lines are maintained, so the instruction cannot fault.
- A futex word is read as `copyOut` would read it ([Futex keys](#futex-keys)).

## Futex keys

A futex queue is identified by what backs the word's page rather than by its physical
frame: the pageset and byte offset for shareable mappings, and the address space and
user address for private memory. Private memory includes the image and entry stack
`loadInitialProcess` places outside the reservation system, which have no mapping
record. Compression, reclamation and expansion move pages between frames without
changing either key, so waiters and wakers always agree, and a reused frame cannot make
unrelated words share a queue. No page is pinned.

The word only has to be readable: a wait never writes it, and a read-only mapping of a
pageset another process writes, as a GPU context's progress page is
([library/gpu](../../library/gpu/README.md)), has the writer's key. The word is read
once, before parking, through the direct map, under
`AddressSpace::regionLock_` (taken by `AddressSpace::FutexWord`). This is the same rule
`copyIn` follows: everything that removes a page from an address space takes that lock.
The page must already be present, since producing one takes the same lock, so
[the syscall path](../syscall/futex.cpp) touches the address, locks, and retries if
reclamation removed the page in between. Waking needs only the key.

Each bucket counts its waiters, so a wake on a bucket nobody waits in takes no lock: a
waiter counts itself before reading the word, and a waker reads the count after changing
it, each across a full barrier, so if the waiter read the old word the waker sees it
counted ([futex.cpp](../sync/futex.cpp)). Finding a waker's key holds the address
space's region lock shared. A mutex unlock that had a waiter at some point calls a wake
whether or not one is still queued, so most of those find the bucket empty.

A wait on a lock's word names the thread that holds the lock, which the scheduler [keeps
running](../scheduling.md#lock-owners) meanwhile.

Two cases leave a waiter to its timeout: unmapping the word while a thread waits on it,
and `vmarAlloc` over a pageset mapping, which turns a shared word into a private one.
Both mean the program is tearing down memory it is using as a lock.

## Images

A pageset is never shown as part of a program's image and mapped writable at once, so code
cannot change under a running program. `vmarMap` with `kVmarImage`
([vmar.h](../../common-include/base/system/vmar.h)) makes an image mapping, which the Loader
uses for every segment it maps from a file (see
[code files](../../library/loader.md#code-files)). While one shows a pageset anywhere, a mapping
of it whose ceiling allows writing is `kBusy`; while a writable one does, an image mapping is
`kBusy`. A copy-on-write span never writes its pageset, so only shared mappings count as writable,
and one made over an image mapping counts as an image, since it shows the same pages until each is
written. Ceilings are fixed when a mapping is made, so `vmarProtect` cannot get around the rule.
`pagesetWrite`, which copies into a pageset with no mapping, counts as a writable mapping while it
copies, and is `kBusy` while an image mapping shows the pageset. An image mapping needs `kExecute`
on the reservation's handle, so only a process that may place code can keep a pageset from being
written.

Each reservation's reverse-map entry (`PagesetMapping` in
[pageset.h](../../kernel/include/kernel/pageset.h)) records whether the reservation shows the
pageset as an image and whether it maps it writable, and the pageset counts both under its
mappings lock, refusing the mapping that would make both nonzero. The entry goes when the
reservation does or no span shows the pageset; until a release looks at the reservation again, an
entry can count a kind of mapping its spans no longer have, which can only refuse more.

The pager's own work is not a mapping: supplying, collecting and discarding pages go on as before.
A file system shortening a file holds a writable mapping of it while the length changes, so it
cannot take pages from a running program, and answers `kBusy` instead. `pagesetSelfTest` checks the
counting, and `useCodeFiles` in [codefiles.cpp](../../apps/testsuite/codefiles.cpp) what programs
see.

## What reclaim is tested for

`freesMemoryLazily` covers [lazily freed memory](#lazily-freed-memory), including the sweep
taking it under a simulated shortage. `offersVolatileMemory` covers the case where nothing
needs the memory: offering pages
moves them into the cache, and withdrawing the offer returns them unchanged.
`purgesVolatileUnderPressure` covers the case where something does: under a simulated
shortage it checks that the pressure level rose, that a watcher of the pressure object
was notified, that the level settled afterward, that the offered pageset was purged
(each of its pages reading as it was or as zeroes, since a purge can stop partway), and
that ordinary memory kept its contents. `reportsEachPressureChangeOnce` checks that a
persistent binding to the pressure object gets one packet per change and none while
the level stays put.

Fault-time reclaim is not tested. A test allocating against its initial free-page count
cannot force it, because the background sweep can free enough memory first, so the
outcome depends on timing. Testing it needs control over the sweep or another entry
point.

## Physical memory layout

[init.cpp](init.cpp) builds the page database from the ranges the boot protocol
provides. `normalizeRanges` page-aligns, sorts and merges them, `placeDirectMap` starts
the direct map at the gigabyte the lowest is in and drops what it does not reach, and
`splitRanges` splits the rest at `kRegionBoundaries`. Each region's page database goes as
high in the region as it fits, clear of what the boot loader left in memory, which each
machine names (`markPageRangeInUse`) before it builds the database.

There is one boundary, at 4 GB. Devices that address 32 bits need memory below it,
and splitting there makes such a request a choice of region rather than a search
inside one. `deviceAllocate` takes an `addressLimit` served this way for an untranslated
device, and the Device Manager limits every device DMA pool with it; for a device an IOMMU
translates the limit bounds its device addresses instead, and the pages come from anywhere
(see [iommu.md](../iommu.md#device-addresses)). Otherwise `takeBlock` allocates from the highest region first, keeping low memory
for requests that need it.

The direct map at `Layout.directMap`, which boot chooses ([layout.md](../layout.md)),
reaches 512 GB from the gigabyte the lowest memory is in, and nothing past 2 TB, where a
compressed page's handle could not name the page storing it (`kCompressedAddressLimit`). A
gigabyte fully covered by a region is one 1 GB entry, and a gigabyte no region touches
is left unmapped, so the map does not cover the 32-bit MMIO hole (the local APIC and
firmware framebuffer, which their owners map uncached or write-combining). A gigabyte a
region only partly covers is mapped with 2 MB entries that stop within 2 MB of the
region's edge, so an alias of up to 2 MB can remain at each end of a run of memory.
Removing it entirely would need level 1 tables.

## Physical addresses

Physical addresses are `physaddr_t`, which is 64-bit, and so is `kPageSize`. A mask
built from a 32-bit page size is `0xfffff000`, which zero-extends against a 64-bit
address and turns any frame above 4 GB into a different, real page. See `alignDown` in
[runtime.h](../include/kernel/runtime.h) and `frameOf` in
[pageset.h](../include/kernel/pageset.h). `checkScatter` in
[pageset_test.cpp](pageset_test.cpp) catches this, but only on a machine with memory
above 4 GB.
