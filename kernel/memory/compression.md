# Compressing memory instead of losing it

`kernel/memory/memory.md` says that anonymous memory stays: only a page that can be fetched again
can be dropped, and a page of a program's heap has nowhere to come from a second time. This is what
that turned into. The page is compressed in place, the frame goes back to the machine, and touching
the address expands it again.

It is not swap. There is no device, no writeback, no ordering against a volume, and no way for it to
fail slowly -- a page that will not compress small enough is left exactly where it is. What it buys
is a rung on the reclaim ladder between the file cache and ending a process, and it is the only rung
that needs no service, no device and no pager to give memory back.

## Where it sits

```
   memory a program offered      dropped; it said to take it and costs nothing to bring back
            │
            ▼
   anonymous memory              compressed in place; comes back for microseconds of processor
            │                    time -- and only while there is still room to work in, see below
            ▼
   the file cache                dropped; comes back from a pager that is itself short of memory
            │
            ▼
   the process holding the most
```

Ahead of the cache rather than behind it, and that is a change to the order `memory.md` describes.
The reason is the failure that file already records: a pressure test stripped tens of megabytes of
cache past the point it needed, killed the file system service, and left every process whose code
had been reclaimed needing a pager that was out of memory. Compression cannot deadlock against the
thing it is trying to help, because nothing outside the kernel is involved in undoing it.

The honest cost of putting it there: dropping four cache pages frees four, while compressing four
anonymous pages at three to one frees three, and it spends processor time at the moment the machine
can least afford it. What makes that acceptable is that the sweep compresses whenever the machine is
under its mark rather than only when it is desperate, so the pages are already small by the time
anything is actually short.

## And it stops before the bottom

Compression runs only while free memory is above half the sweep's mark. Below that the ladder skips
it: the cache is dropped, and then the killer.

That is not a tuning number, it is what compression is. To give a page back it has to take one
first, because a block needs a store page to go in. And what it hands back is memory that costs a
fresh page to use again -- so a page taken from a program near the bottom is a page that program
cannot get back, and it dies on the instruction that wanted it.

Which is exactly the failure `memory.md` records for the file cache, and a version of this without
the floor reproduced it faithfully: at nothing free, the sweep took the shared pages of half a dozen
services, and every one of them died on the next instruction of code it no longer had. The console,
the compositor, three drivers and the volume manager, all faulting at the same address in the same
library.

Dropping a page needs no page, which is why the cache is what belongs at the bottom and this does
not. **Compression is what gets ahead of a shortage, not what survives one.**

**Compression is a sweep activity and never a fault activity.** `AddressSpace::fault`'s ladder --
reclaim once, kill once, rethrow -- does not change. A fault is inside the address space a
compressor would need the region lock on, and a fault that stopped to compress a run of pages would
be a fault that took eighty microseconds.

## Two places anonymous memory lives

**A `Source::kZero` pageset**, which `pagesetCreate` makes. It has a slot table, a reverse map and a
reclaim clock already, so compressing one is a new slot tag and nothing else.

**A `Vmar` span of `Kind::kAnonymous` or `kCopyOnWrite`**, which is a heap, a thread's stack and
every `MAP_ANONYMOUS` mapping. These have no pageset at all: the only record of a page is its page
table entry, which is what the compressed entry type below exists for.

The second is where the memory is, and it is reachable without a new reverse map for one reason:
those pages are private to exactly one address space by construction -- that is what makes them
count as private -- so a forward walk of that address space's tables is an exact reverse map for
them.

## The store

`kernel/memory/compress.cpp`. Variable length blocks in whole pages taken from the physical
allocator and reached through the direct map. The shape is the physical allocator's one level down:
a page carries the description of what is in it, so a block's address alone says which size class it
belongs to and there is no side table to keep in step.

```
   +0     header, 64 bytes: class, block count, used count, a free bitmap,
                            and the class's partial list threaded through the pages themselves
   +64    block 0    ]  two bytes of compressed length, then the block
   +64+B  block 1    ]  B is the class size, a multiple of 64
```

**The largest class is derived, not chosen.** A store page holds `floor(4032 / size)` blocks, so the
compression ratio of a class is exactly the number of blocks in its page. A class whose page holds
one block stores a page in a page: it saves nothing at all and costs a decompression every time the
page is touched. So the largest class is the largest that fits **twice**, which at 64-byte
granularity is **1984 bytes** -- and no store page anywhere holds less than two pages' worth. A page
that will not compress that small is left uncompressed, which costs nothing.

An all-zero page gets a handle and no block, because that is what a fresh anonymous page is and what
`calloc` leaves behind, and storing twenty-six bytes to say so would be storing something.

**Running out of memory is answered, not thrown.** A caller is part way through taking an address
space's entries down with a page in its hand that it must not lose, so "not stored" is the only
answer it can act on. Compression must never destroy a page it could not store.

The compressor's ten kilobytes of working memory are static rather than on the stack, which is four
pages with a guard page under it. That makes compression one at a time across the machine, which is
what it already is -- the sweep is one thread.

## The handle, and where it fits

Thirty-six bits: an all-zero marker, the store page's frame number, and the block index. It is sized
by the tightest place it has to fit, which is a page table entry.

`Pte::Type::kCompressed` is 6, following `kProtected` exactly -- an entry the hardware sees as
invalid that the kernel can still read something out of -- except that what it carries is a handle
and not a frame, so `physicalAddress()` must not be asked of one. The handle sits at bits 12 to 47,
which is the aarch64 frame number field exactly and the low thirty-six of the x86-64 one. The copied
bit is where the hardware copied bit already is, so `copied()` reads one place whatever kind of entry
it is looking at.

Six exhausts the even values three bits hold. A fifth software type has to widen the field to four,
which is free on both ports.

A pageset slot has far more room and uses the same handle anyway, two encodings of one thing being
one more than is needed.

**On x86-64 this is an L1TF exposure and is accepted.** A non-present entry whose bits look like a
physical address can be speculatively used to probe the cache, and the handle names a real store
page. The same is already true of `kProtected`, which carries a genuine frame in the same field.
Mitigating it means setting a bit above the machine's physical address width, which is not portable
across the 46-, 48- and 52-bit machines this would have to run on.

## Taking a page

The part that is easy to get wrong: **a write to a page that is present and writable does not
fault.** A compressor that read the page first would be racing a writer on another processor and
would store half of each. So the mapping breaks before the page is read, and the two places this
happens solve that differently because they have different tools.

**An address space** (`Vmar::compressSome`) holds the region lock for the whole run, so a faulter
simply waits:

1. Detach every entry of a run of eight, saving the frames. One invalidation for the run.
2. Compress each. A page that will not fit, or a store that could not grow, has its entry put back
   exactly as it was found -- rebuilt from the mapping, which is exact because the only pages a
   sweep takes are mapped at their record's permissions.
3. Free the frames, after the invalidation and never before: a frame returned while anything can
   still reach it is one the allocator can hand to another processor and zero underneath whoever is
   translating through a stale entry.

**A pageset** (`Pageset::compressSome`) cannot hold a lock across the walk, because taking a page out
of every mapping of it means reaching address spaces and the pages lock is the innermost lock a fault
takes. So it uses a state instead, and a fault cancels rather than waits:

1. The slot becomes `kCompressing`, still carrying the frame.
2. `writeProtect` takes the right to write away everywhere it is mapped.
3. Compress.
4. If the slot is still `kCompressing`, write the handle; otherwise throw the block away.

A write that lands in between faults, meets `kCompressing` in `Pageset::produce`, puts the frame
back and carries on -- and the compressor finds the slot changed. Nothing waits, and a page hot
enough to be touched mid-compression is one that does not get compressed, which is the behaviour
wanted anyway. A read is shown the frame and refused the right to write, so a reader never waits
either.

## Bringing it back

In `Vmar::fault`, before the pageset is consulted and without asking what kind the span is. The entry
is more specific than the record: a compressed page in a copy-on-write span is the copy, already
taken, so there is nothing to copy from and the pageset must not be asked.

The order is what makes it safe under a shortage. The page is allocated first, so that a failure
leaves the entry and the block exactly as they were and the retry loop in `AddressSpace::fault`
comes back to the same state. The block is freed last, after the entry is installed, so that nothing
before it can fail with the page already gone.

It comes back at the mapping's permissions outright. There is no read-only stage: a read-only entry
exists to bring a first write back to be asked about, and this page is the address space's own with
nothing left to ask. The copied bit comes back with it, because `freeCopiedUserPages` reads it to
decide whether the frame is ours to give back.

## Choosing what to compress

Two clocks, mirroring the two the file cache already has, and they are clocks rather than
approximations of age: there is no page aging here, and `services/files.md` explains at length why
there cannot be until a per-page reverse map exists.

The outer one walks the live process list from a cursor, sweeping a few address spaces each time.
The killer ranks -- it has one choice to make and has to make it well -- but a sweep that always
began at the largest process would compress the same pages of the same process over and over while
everything else kept all of its. The inner one is a cursor into the address space, for the reason
`Pageset::reclaimCursor_` exists.

**The walk skips absent tables whole**, and it has to. A reservation is as large as its owner asked
for and is mostly empty address space, so a walk that stepped a page at a time spent its entire
budget on addresses nothing had ever touched: a process holding memory a hundred megabytes up was
never reached at all, and the sweep compressed the first few megabytes of its heap over and over.
The budget is a bound on pages that are there, not on addresses that could have been.

`Process::largest()` ranks by private pages plus **what the compressed pages occupy**, which is
tracked per address space in bytes because it is a fraction of what they would occupy as pages.

Both halves of that matter, and the wrong version was tried first. Leaving compression out of the
ranking makes it a way to hide from the killer rather than a way to be smaller. Counting a
compressed page as a whole frame is worse the other way: a process whose memory had compressed ten
to one looked ten times larger than it was, and the sweep that was saving it from being killed is
what got it killed instead. It took the test harness with it.

## Seeing what it does

Three numbers reach `sysctl`, and they only mean anything together: `memory.compressed` is what is
held as it would be if it were pages, `memory.store` is what holds it, and `memory.decompressions`
is how many have been expanded again since boot. `free` prints the first two on a machine that has
compressed something and stays quiet on one that has not. `memory.compression` says whether the
machine was asked to do this at all.

The ratio of the first two is the question. Below about two to one it is not paying for its
processor time, and the largest size class exists to make that arithmetic hold. A run of the test
suite reports around twelve to one, on test data that compresses better than a real workload will.

`decompressions` is the counterpart of `faultReclaims` and is there for the same reason: the path
leaves nothing else behind. A machine expanding as fast as it compresses is paying for the same
pages twice, which is the thrash this has no aging to prevent.

**Tracing is its own category, `compress`, and that is a correction.** Putting the spans in `kPager`
was tried and it does not work: a run of the test suite emits fifty thousand fault spans and a few
hundred compressions, and the per-processor buffers are full of the first long before the machine is
short enough to do the second. Every compression was dropped. The category meant to make them
visible was what hid them.

```bash
tools/run.py test x86_64 --headless --trace=compress
tools/trace-report.py build-x86_64/run.log
```

which on the suite reports a `compress` span of about 44 microseconds over nine thousand runs and a
`decompress` of about 139. Those are the guest's emulated microseconds and are for comparing, not
for believing -- but the first is what sizes `kCompressRun`, and at eight pages a run it is close
enough to the eighty microseconds budgeted for it to be worth measuring again on real hardware.

## Turning it off

`compress=off` on the boot command line, or `--compress=off` to `tools/run.py`. Its use is running
the same workload both ways: nothing else here says whether compression is worth what it costs on a
given machine, and a number without something to compare it against is not an answer.

The kernel does not read that word. `library/commandline.md` says every word on the line is user
space's, so the Loader reads it and calls `systemCompressionControl`, which is the arrangement
`trace=` already uses. Unlike `trace=` the call is gated on a right, because this changes what the
machine does rather than what it reports: compression is the rung above ending a process, and a
program that could turn it off could make the machine start killing things.

Only compressing stops. Pages already in the store still come back when they are touched, because a
page nothing could reach would be a page that was lost.

## What is not here

**Compaction.** The store never moves a block. A long-running machine can end up holding size-class
pages with a few blocks used each, and a page comes back only when its last block goes -- which has
already been seen: a run that expanded most of what it had held 105 pages in 351.

**Aging.** Named again because it is the thing most likely to make this a loss rather than a win. A
clock compresses pages that are in use, which are then expanded on the next touch and compressed
again on the next sweep: processor time spent for no memory. Nothing here measures that yet.
