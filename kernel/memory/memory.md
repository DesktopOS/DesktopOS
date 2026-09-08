# What running out of memory is here

This system overcommits. A reservation produces no page, a page arrives when something touches it,
and nothing counts what has been promised because nothing was promised. What it does instead of
refusing is give memory back: the file cache is memory the kernel took on its own initiative and can
return, a program can offer memory of its own on the same terms, and everything that is left is
measured and reported so that the system and the programs on it can see the same thing.

That is the whole of the model. The rest of this file is why it is not the other model, what each of
those pieces is, and what is deliberately still missing.

## The shape

```
                        ┌─────────────────────────────────────────┐
   free pages  ─────────┤                                         │
   (physical.cpp)       │   evaluatePressure                      │
                        │     available = free + cache            │──► MemoryPressure
   file cache  ─────────┤     against total, with hysteresis      │      kNormal
   (pager pagesets)     │                                         │      kWarning
                        │   run by the sweep, and by any fault    │      kCritical
   offered memory ──────┤   that had to reclaim                   │         │
   (volatile pagesets)  └─────────────────────────────────────────┘         │
        │                                                                   │
        │                                                          Pressure (Kind::kLevel)
        └──────────────► reclaim list ◄── file cache                        │
                              │                                     objectWaitAsync
                              │ reclaimPages                                │
                              ▼                                             ▼
                     offered first, cache behind it,               a program that gives
                     what was taken moves to the back              something back
                              │
                              │ nothing left to give
                              ▼
                     end the process holding the most
                     private pages, and wait for it
```

## Why not strict commit

The alternative was the Windows model: count what has been promised, refuse a promise that does not
fit, and never fail a touch. It was designed and costed before it was rejected, and the reasons are
worth keeping so that it is not reopened by accident.

**A commit limit works because it is generous, and ours would not be.** Windows' limit is RAM plus a
pagefile that grows. There is no swap here, so the limit would be RAM alone — the configuration
Windows users complain about. It would refuse work that would have succeeded.

**The refusals would land on programs that cannot take them.** Outside the kernel, `kNoMemory` today
appears almost entirely as services passing an error to their own callers, not as anything
recovering from a kernel refusal. Ported code does not check.

**Every over-reserving pattern would become a bug to fix first.** `library/base/mlibc/thread.cpp`
gives each thread a 2 MB stack it touches a few kilobytes of. Ten processes averaging four threads
would commit 80 MB to nothing on a machine that boots with 512 MB.

**And the accounting would sit on the correctness path.** `vmarAlloc` and `pagesetAlloc` are both
idempotent by contract, so charging what was asked for rather than what changed leaks without bound.
Page tables are shared between mappings and freed only when the address space is, so they cannot be
charged per mapping at all. `Pageset::supply` moves frames out of one pageset and leaves the offset
claimed. Each is a place a counter drifts, and a drifting counter that is enforced against refuses
valid work for reasons nobody can reconstruct.

Fuchsia's Zircon has no swap, no `fork`, and a VMO/VMAR object model this one is visibly descended
from, and it chose overcommit with pressure levels. That is the closest prior art there is.

## What is counted

**Private pages are counted alongside resident ones.** A shared page counts in every address space
that maps it, so a resident count says what a process is using and not what ending it would give
back. The private count is the pages the address space owns outright — memory it produced and the
copies it took — and it is what the killer ranks by.

```cpp
uint64_t residentPages() const;
uint64_t privatePages() const;
```

The two diverge exactly where it matters. Showing a pageset's pages raises resident and not private;
the write that takes a copy-on-write copy raises private and leaves resident alone, because one page
went out as the other came in.

**Resident pages are counted on `AddressSpace`, not on `Process`.** A reservation's pages are
resident in the address space it reserves from by construction. A `Vmar` handle can be duplicated
into another process and a pageset can be mapped by several at once, so a count kept per process
could be given back by one that never took it; this one cannot be.

The page granular operations report what they did, because a range call skips pages that are already
there or already gone:

```cpp
struct PageTableChange {
  uint64_t pages;
  uint64_t tables;
};

struct PageRelease {
  uint64_t pages;
  uint64_t owned;
  uint64_t compressed;
};
```

`compressed` is counted apart from the other two rather than inside them, because a page held
compressed gave its frame back when it was compressed: what a release returns for one is the block,
and subtracting it from the resident count a second time would make that count drift.

`owned` is what a release actually returned to the machine, which a range cannot be asked for as a
whole: a copy-on-write span is mixed once some of its pages have been written, and the bit that says
which is the one `remapCopiedUserPage` already sets. That is what makes the counts exact rather than
approximate. Every caller of those operations is
`AddressSpace` or a `Vmar` of one, and there is nowhere else for a page to enter an address space.

**Kernel pages are counted at `commitPages`**, the one place the kernel takes a page of memory for
itself. The subtraction is not only `decommitPages`: `freePool` takes a whole block down through
`releaseReservation` without passing through it, so `unmapPageRange` reports what it really detached
and both paths use that. Counted the naive way the total only ever grew.

**Kernel pages are not the only memory the kernel holds for itself.** `commitPages` is one funnel of
three: the file cache's pages come straight from the allocator and are counted by `writeSlot` below,
and the compressed store's are counted where it takes and gives them back. All three are memory that
is in use and none of it is free, so the totals agree -- what having three buys is being able to say
where it went.

**The file cache is counted through one funnel.** `Pageset::writeSlot` is the only place a slot is
written, so the size of the cache is maintained where a page arrives or leaves rather than at each
of the several sites that move one. It is an upper bound on what a sweep could recover: a page a
write has dirtied stays until the pager collects it, and this does not tell those apart. Following
the dirty bit through every place it is set and cleared would buy a number that is only ever a
little too high, and only while a write is outstanding.

## What is given back, and in what order

Reclaim is the whole of what this system does instead of refusing. Two kinds of memory can be
returned, and the order between them is a decision:

**Memory a program offered goes first.** `pagesetSetVolatile` puts an anonymous pageset's pages on
the reclaim list; a dropped page reads as zeroes again the next time it is touched, and `retained`
on the way back is the only way to ask whether anything went. A program that offered memory said to
take it, and nobody said that about the file cache — the kernel filled that on its own initiative
for programs that only read files.

**The stronger reason is that a file page is not as cheap to drop as it looks.** Under real pressure
it is fetched again by a pager that is itself short of memory, and a page of a running program's code
taken at the wrong moment cannot be brought back at all. An early version of the pressure test
stripped tens of megabytes of cache past the point it needed and killed the file system service, and
every process whose code had been reclaimed then needed a pager that was out of memory.

**What a sweep took moves to the back.** A sweep starts at the front and stops as soon as it has what
it asked for, so without this the pagesets at the head were stripped over and over while those
behind them kept everything. `Pageset::reclaimSome` already carried a cursor for the same reason one
level down, over the slots rather than over the list.

**And a fault reclaims rather than dying.** `AddressSpace::fault` catches the shortage where no lock
is held — unwinding has released `regionLock_` by then, and `reclaimPages` reaches into address
spaces so it may not run under it — gives the cache back once, and retries through the loop that was
already there for waking after a pager wait. A fault still short after that rethrows, so a real
shortage reads as it always did. Before this, a fault that could not get a page destroyed the
process at the faulting instruction with megabytes of droppable pages sitting in the cache.

## The level, and being told about it

`MemoryPressure` is measured against free memory plus the cache, because a machine whose memory is
all cache is not short of any. It is worked out by the sweep and by any fault that had to reclaim —
the second is what makes it timely, since a fault that reclaimed is the earliest evidence there is
and the sweep would announce a quarter of a second after a burst was over.

Each level is entered at one mark and left at a looser one, so a machine sitting on a threshold does
not announce a change every time the sweep looks. Rising is immediate. Falling clears the looser
mark, and a level that clears every mark at once falls all the way rather than a step at a time,
because memory comes back in the lump a program gives it back in.

Delivery needed a third `Object::Kind`. Neither of the two that existed says "this state changed,
come and look": a broadcast is signalled once and for good and finishes its registrations with the
packet that reports it, so a state that moves twice needs a watcher to register twice; a counting
one is arrivals, and since nothing drains a state its count would climb for as long as the system
ran and mean nothing when it got there.

```cpp
kLevel,  // wakes everything, keeps its watchers, a flag rather than a count
```

`systemPressureObject` hands back the one pressure object there is and `objectWaitAsync` binds it to
a port. What arrives is that the level moved and not what it moved to, so a watcher woken late reads
what is true when it looks rather than a queue of what used to be. The object is built on the first
ask, so a machine whose programs never watch pressure never builds it and never signals it.

## What is not here

Named so that their absence is a decision rather than an oversight.

**A priority policy for the killer.** What there is ends whoever holds the most memory of its own.
That is one line of policy and a deliberately poor one: it knows nothing of what a process is for,
so a large and important program is a better victim than a small and useless one. What it replaces
is worse — the process that faulted next, which is to say whichever one happened to touch memory
first — but a real policy would rank by what a process is worth as well as by what it holds, and
that needs something on `Process` that says so.

**A per-process cap.** Likely on resident pages rather than on promises, which makes it a fault-time
question and belongs with the priority policy above.

**Swap.** Still nothing writes a page anywhere. What anonymous memory does instead is compress in
place: the frame goes back and the page comes back when the address is touched, which is a rung of
the ladder above and is `kernel/memory/compression.md`. That is not swap and does not become it --
there is no device, no writeback and no ordering against a volume -- and a page that will not
compress is simply left alone. `services/files.md` still describes what a real swap device would
mean: a fourth pageset source whose fetch goes to it, which is the same shape as a file.

**A consumer of pressure.** Nothing in the tree gives memory back when asked yet. The compositor's
surfaces and the volume layer's buffers are where to look first.

**Dirty pages told apart from clean ones in the cache count.** The number reported is an upper bound.
It is wrong only by what is dirty, and only while it is.

## Phases

| | | |
|---|---|---|
| 1 | A fault gives the cache back instead of killing the process | done |
| 2 | Resident, table and kernel pages counted and reported | done |
| 3 | A pressure level, and a program can be told when it moves | done |
| 4 | A program can offer memory it can rebuild | done |
| 5 | Ending the process that holds the most of its own | done |
| 6 | A priority policy, and what a process is allowed to hold | |
| 7 | Anonymous memory compressed rather than kept whole, `kernel/memory/compression.md` | done |
| 8 | What that costs and saves, reported and traced, and a boot that can turn it off | done |

Phase 1 is first because it is the only one that fixes a bug rather than adding a number, and
because everything after it is easier to trust on a system that stopped killing processes over
memory it could have had back. Phase 5 is deliberately last, because it is the piece that decides
who loses and the four before it are what make that decision an informed one — the killer ranks by a
number phase 2 built.
