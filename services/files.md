# What a file is here

A file is a pageset. Its pages are the page cache. The file system is its pager.

That is the whole of the model. Reading a file is mapping it and touching memory: no system call,
no message, and no copy once a page has arrived. Two programs reading one file touch the same
physical pages, because there is one pageset and both of them mapped it. A page the machine needs
back is a page the kernel unmaps and frees, and the fault that follows asks the file system for it
again -- which is safe for exactly the reason it is a file: the bytes are still on the disk.

The rest of this file is what each of those words means, what is already in the tree to build it
on, and what has to be written. The table at the end says which phase owns which part.

## The shape

```
  program ──ServiceRegistry::open("vfs")──► Vfs.root() ──► Directory
                                                              │ open(name)
                                                              ▼
                                                            File.map()
                                                              │
                                                     pageset handle + window
                                                              │ vmarMap
                                                              ▼
  kernel                                            touching memory is reading
                                                              │ fault
           ┌──────────────────────────────────────────────────┘
           │   Pageset, Pager source. These pages are the page cache.
           │
           └── kPager/kRead {key, offset, length} ──► a file system service
                                                            │ extent(inode, offset)
                                                            │ Block.read into scratch
                        ◄──── pagerSupplyPages (moves) ──────┘
                                                            │
                                            services/volumes ──► a block driver ──► disk
```

Four processes and one kernel object, and the kernel object is the interesting one. Everything
below `Vfs` already exists; everything to the right of the fault does not.

## Why the kernel owns the cache

The alternative was a cache in the file system service: a pageset per open file that the service
fills and hands out. It is simpler and it is wrong, for one reason.

**Only the kernel can take a page back.** Reclaim means unmapping a page from every address space
that has it mapped, shooting down their translations, and freeing the frame. A user space service
holding a pageset handle can do none of those things, and giving it a way to would be giving it a
way to unmap other processes' memory. So the decision of which page goes has to be the kernel's,
which means the accounting has to be the kernel's, which means the pages have to be.

There is a second reason and it is nearly as good. The kernel already has this object. A
`Pageset` is a container of physical pages that outlives every mapping of it and that any number
of address spaces can have a window onto -- which is a page cache with the name filed off. Putting
a second one above it would be two things claiming the same pages.

So the split is: **the kernel owns the pages, the file system owns the contents.** The file system
says what bytes belong at an offset and where to get them; it never decides how long they stay.

## One pageset, three sources

`Pageset` is a size, a table of per-page slots, and a *source* that answers for a slot that has no
page yet.

```cpp
class Pageset : public Object {
public:
  using Rights = PagesetRights;

  void allocate(size_t offset, size_t size);
  PagesetFault fault(size_t offset, size_t length, bool allowPager = true);
  void supply(size_t offset, Pageset &from, size_t fromOffset, size_t size);
  void fail(size_t offset, size_t size, SystemCallError error);
  bool directMapped() const;

private:
  std::unique_ptr<Source> source_;
  ...
};
```

**`Zero`** is what `pagesetCreate` makes. A slot with no page produces a zeroed page, which is
anonymous memory.

**`Fixed`** is what `pagesetCreatePhysical`, `pagesetCreateContiguous`, `pagesetBootArchive` and
`pagesetDeviceTable` make. The page at an index is `base + index * kPageSize` and it is present
from the moment the pageset exists, so there is no slot table at all: a pageset over a whole
device aperture costs what a pageset over one page of it does. This is the arithmetic
`PhysicalPageset` and `ContiguousPageset` already do, kept exactly.

**`Pager`** is what `pagerCreatePageset` makes. A slot with no page posts a `kPager/kRead` packet
to a port and the faulter waits. It holds the shared pager state, the hook that lets the pager
find every pageset it made, and the preallocated completion request that makes detach unable to
fail for want of memory.

### Why one class rather than four

Because the container is the same in all of them and only the source differs. `AnonymousPageset`
and `PagerPageset` are today two flat tables of `physaddr_t` with two small state machines over
them -- `kUnallocated`/`kAllocated`/present against
`kMissing`/`kPending`/`kPresent`/`kFailed` -- and every one of the things this document goes on to
add would otherwise have to be written into both of them: the reverse mappings, the reclaim
states, the dirty bit, the two-level table. Writing them once is the point.

Three things fall out that are worth having on their own.

**Supply can one day move rather than copy.** `pagerSupplyPages` allocates a fresh page and memcpys
the source into it, and with one slot representation there is nothing to copy: the source's slot is
emptied and the frame is installed in the target. That is where this is going, and it cannot go
there yet -- **the move needs the reverse mappings**. A page taken out from under a mapping of the
source leaves that mapping translating to a frame this pageset now owns and will one day free,
which is a use-after-free across two processes and not a shortcut. Refusing to move out of a mapped
source is not a fix either, because writing the buffer through a mapping is how a pager fills one.
So the move is listed with the reverse mappings that make it safe, and until then supply copies.

**`pagesetAlloc` means something on every kind.** `PagerPageset::claim` throws today, because
every offset of a pager-backed pageset exists from creation. That is a property of how
`pagerCreatePageset` is used rather than of what the object is, and a sparse file wants the other
behaviour.

**A slot is eight bytes.** A `physaddr_t` with the state in the low bits, exactly as
`AnonymousPageset` already encodes `kUnallocated` and `kAllocated`: every page the allocator hands
out is page-aligned, so the low twelve bits of a slot are free and no address a slot can hold
collides with a sentinel. The pending request and the retained error, which only a pending or a
failed page has, move to a small side table keyed by index. `PagerPageset::Page` is thirty-two
bytes today, so a gigabyte file's metadata falls from eight megabytes to two.

Two megabytes is still eight bytes per page of a file nobody has read, which is the flat table's
real cost and not something a smaller slot fixes. The answer is a second level whose leaves are
allocated when a range is first allocated rather than when the pageset is made. It is not done
here because the fault path may not allocate -- a slot the fault handler can index is a slot it
can fill without asking anyone for memory -- and making that true of a two-level table is a
separate piece of work with its own way of being wrong.

## The fault, end to end

A hardware fault reaches `AddressSpace::fault`, which finds the reservation covering the address
under the region lock, asks it, and releases the lock before doing anything else. The reservation
asks the pageset. What comes back is one of four things, and the interesting two are the ones this
model turns on: **a page that is not there** and **a page that is not there yet** are different
answers. The first fails the mapping. The second is a question user space can still answer.

For a pager source, a slot with no page becomes a `PagerRequest`: one port packet and one
broadcast wait, shared by every thread faulting anywhere in the run it covers. Every later faulter
gets the same request back, so a page a hundred threads want costs one message. The packet goes on
a queue of the port's that cannot fail and cannot allocate, because the packet's storage is the
request's own -- a fault must not be able to fail because a port's ring was full.

The faulter waits. The pager reads the packet, fetches the bytes, calls `pagerSupplyPages`, and
every waiter wakes and **starts over** rather than trusting anything it saw before the wait.
Supply, failure, detach, unmap and a protection change all wake through that same object, which is
why starting over is the only correct thing to do and why there is only one way to be woken.

### A fault asks for a run

A pager request today covers one page. Sequential reading of a megabyte is then two hundred and
fifty-six faults, two hundred and fifty-six messages and two hundred and fifty-six replies, which
is a worse read path than the one this replaces.

So a miss walks forward over slots in the same state and builds **one** request covering the run,
marking every page of it pending against that request. Supplying more than was asked is already
permitted -- it was put there for readahead -- so the shape of the answer does not change.

And when the fault resolves, the mapping installs a translation for every already-present page of
the run rather than only the faulting one. That costs a loop over slots the handler has already
looked at, and it is what makes a second pass over a file that is entirely cached cost almost
nothing.

### A pager may not fault on its own pages

`AddressSpace::touch` is what every system call that takes a user pointer goes through. It faults
with the pager disabled, so a pointer into a page the pager has not supplied is refused rather
than waited for. The reason is exact and has to survive: a pager that could block inside a system
call on a page of its own pageset would deadlock against itself, and a pager whose staging buffer
could fault would recurse.

But the rule as written is broader than the reason. A program that maps a file and hands a pointer
into it to `channelWrite` is not a pager and cannot deadlock, and today it gets `kAccess` from a
mapping that is perfectly valid. So the guard narrows to what it is guarding: a thread that is
servicing a pager request does not wait, and everything else does.

## What a file system supplies

A file system says where a byte is. It does not move bytes, it does not own pages, and it does not
know what a fault is. Everything else lives in `library/filesystem`, which is `libfilesystem.so`:
one object in the boot archive that FatFs and DesktopFs are both bound against.

```
library/filesystem      the pager loop -- one port, requests in, supplies out
                        the block reader -- a pool of staging buffers, several transfers in flight
                        readahead and run coalescing
                        the cache: one pageset per file, keyed by inode
                        the Directory and File servers
                        mount registration and probing
        ▲          ▲
        │          │    struct Format {
        │          │      bool probe(Block &, Geometry &);
        │          │      Async<bool> list(Inode, std::vector<Entry> &);
        │          │      Async<Extent> extent(Inode, uint64_t fileOffset);
        │          │    };
        │          │
  services/fatfs/fat            services/archivefs/archive
```

`extent(inode, fileOffset)` answers with a device block and how many consecutive bytes of the file
live from it. That is the whole contract, and it is enough: given a pager request for a run of
offsets, the library asks for the extents that cover it, coalesces adjacent ones, issues the block
reads, and supplies. A file system that has no extents -- a compressed one, a network one -- would
need a second entry point that produces bytes rather than locations, and that is a real extension
rather than something to design in now.

`services/fatfs/fat.cpp` already has the pieces and already has the discipline this asks for:
it decodes bytes and reads nothing, so that the awaits are in one file and the byte layout is in
another. Its chain walk becomes `extent`, its `Scanner` becomes `list`, and `readGeometry` becomes
`probe`.

### The archive is the degenerate case

The boot archive is already in memory, in a pageset, at a known address. Its files do not need
a pager and must not have one: paging in a page from a page that is already there is a message and
a copy in exchange for nothing.

So `File.map()` answers with a pageset **and a window into it**:

```capnp
interface File {
  info @0 () -> (size :UInt64);
  map  @1 () -> (pages :UInt32 $Rpc.handle(pageset), offset :UInt64, size :UInt64);
}
```

The archive hands back the one pageset it already has and the offset of the file within it, which
works because `tools/mkbootarchive.py` page-aligns every payload. A FAT file hands back a pageset
of its own and an offset of zero. Both are files and a caller cannot tell which it has.

The window earns its place twice more: it is what makes a file smaller than a page well defined,
and it is what a file system that packs several small files into one pageset would need. Bytes
between `size` and the end of the last page read as zero -- which the archive format already
guarantees with its trailing zero byte, and which the library supplies for everything else.

### There is no `File.read`

It was removed rather than kept beside `map`, for three reasons in increasing order of
seriousness.

It is a copy that does not have to happen. It is a message that does not have to be sent. And a
file system service that implemented it would have to read its own file's bytes, which means
either touching a mapping of a pageset it is the pager for -- a deadlock -- or keeping a second
path to the same bytes that does not go through the cache, which is the thing this whole design
exists to stop.

A terminal, a pipe and a socket are not files and are not mappable. When they exist they get a
`Stream` interface, and a `Directory` will hand out either. That is a distinction POSIX also makes
and hides; here it is in the type.

## The namespace does not change

`Vfs` serves one method, `root()`, and there is deliberately no `resolve(path)` anywhere: a
`Directory` handle is the capability, a path is walked one component at a time by the caller
through the walk in `library/base-cpp/vfs.cpp`, and a container is a process handed a different root. None of
that moves. A file is reached the same way it is reached today and only what a `File` can do
changes.

The one thing that becomes true is that **the Loader can load a program from any file system.**
`loader::placeImage` already takes a pageset and an offset into it, and already maps read-execute
segments shared with whatever produced them and writable segments copy-on-write over it; the only
reason it is archive-only is that the archive was the only pageset a file could be. Placing an
image therefore needs nothing. What needs changing is everything that finds one --
`resolveGraph`, `loadGraph` and the manifest reading all walk the archive's table -- so this is a
phase about the Loader reaching the namespace rather than about images, and it is where `/Desktop`
stops being a second private view of bytes the namespace also serves.

There is no bootstrap problem in that, only an ordering one: the Loader implements the service
registry the namespace is opened through, so it opens its own. The archive stays the source for
everything that has to exist before a volume can be mounted.

What that came to is a `Source` -- the one thing the loader asks of wherever images come from, which
is an object by name -- and a pageset per object rather than one for the whole graph. The archive is
one mapping of every file, so finding one in it is arithmetic and every object shares its pageset. A
directory of the namespace is walked and mapped before the graph is resolved, because resolving one
is straight-line code and reaching a namespace is a message per component; a libraries directory
holds a handful of files, and a mapping of a file is demand paged, so the pages nothing reads cost
nothing. A bare name is an application of the archive and a path is somewhere in the namespace, and
below that distinction the two are the same code.

## A file system is a service

Two branches of a `mount` method is not a plug-in point. The matching machinery already exists one
layer down -- `services/devicemanager` reads manifests, matches identifiers, and hands each device
to whoever claimed it -- and file systems get the same treatment rather than a second one.

A manifest names what it can read, beside the `devices` and `system` keys it can already carry:

```json
{ "program": "FatFs", "services": ["filesystem.fat"], "filesystems": ["fat"] }
```

`FileSystem` gains `probe(source)`, the namespace asks every file system in turn, and the first
that recognises the source mounts it. A new format is a decoder and a manifest entry.

**The names in that key match nothing.** They are there to be said in a log -- which format claimed
a volume -- because a volume already says what it is in its first block, and a name in a manifest
that had to agree with what somebody wrote on a disk would be a second place for the answer to be
wrong. What makes a program a candidate is having the key at all.

**Probing is mounting.** What a probe reads is the whole of what a mount reads, so what it finds is
kept and the mount that follows a successful probe answers out of it. A source nothing recognises
costs one read of its first block per format, and a format asked about a source that is not a
volume at all answers without reading anything.

The namespace reads the manifests itself, out of the boot archive, the way the Device Manager reads
the same manifests to match drivers. It is one file per program either way, and each reader takes
the keys it cares about.

## Reverse mappings

Two things need them: taking a page back, and moving one from a pager's buffer into the cache
instead of copying it. Both come down to the same missing edge, and the kernel does not have it
today for a specific reason: a pageset holds no reference back to the mappings of it. `AnonymousPageset` says so outright, and it is true
for a good reason -- a pageset that pointed at address spaces would be a cycle nothing collects,
and the lock that protects a pageset's pages is deliberately the innermost lock a fault takes.

So the reverse mapping is a separate list with a separate lock, and the rule that keeps it safe is
that **nothing ever holds one of these locks across the other.** The reverse-map lock is the inner
of the two -- `Vmar::map` takes it with the region lock held -- and what makes a walk in the other
direction safe is that it lets go before it needs a region lock:

- `Vmar::map` registers the reservation with the pageset. **Per reservation, not per span**: a span
  is a range allocator's payload and gets copied as neighbouring addresses change, so a hook inside
  one would be a hook inside something that moves. An entry is removed when the reservation goes and
  not before, so a reservation that has stopped mapping the pageset costs a walk that finds nothing
  -- cheaper than following every split and merge.
- A walk takes the reverse-map lock, copies the mappers into a local vector holding a reference to
  each, and drops it. The vector is sized outside the lock and filled inside it, there being no
  allocating under a spinlock, and retried if the list grew in between.
- It then takes each address space's region lock in turn and asks that reservation to take the page
  down wherever it shows it -- which is a walk of its spans, because a pageset offset says nothing
  about where a reservation put it, and one reservation may show the same offset at two addresses.

**The page is taken down by frame and not by address.** Between a page leaving a slot and the walk
running, a faulter can have put a different one at the same offset, and taking that one down would
be taking down a page that is legitimately there.

Supply moves on that walk. The frame is taken out of the source first and out of the mappings of it
second, which is the order that matters: a frame revoked before it was taken could be faulted
straight back in, and one taken before it was revoked is one nothing can reach through an entry
that still names it, because it does not belong to the target until it is installed. A mapping of a
page that was given away then faults a fresh page of zeroes.

A fault that races a reclaim meets a slot in a state of its own with a `PagerRequest` on it, and
waits on the same broadcast object every other faulter waits on, then starts over and refetches.
There is one waiting mechanism in this system and reclaim does not add a second.

A page is given back in one order and it is the order that makes it need no waiting at all: the
frame is taken out of the slot **first**, leaving the offset claimed and empty, and only then out of
the tables. A faulter arriving in between asks the pager and is given a page of its own, and the
walk cannot touch that one because it names the frame it took. There is no reclaiming state and
nothing waits on one.

Victims are chosen by a clock over each pageset's slots. The sweep is a thread of its own at low
priority, because giving memory back is work to do when the system is otherwise idle, and it looks
at how much is left rather than being told: telling it means signalling from inside the allocator,
and the allocator is reached from under the innermost lock a page fault takes. A wakeup that finds
nothing to do costs less than getting that wrong.

**What is not chosen by is age.** The reverse map is one entry per reservation, which is what
finding the address spaces that could be showing a page needs; reading a page's accessed bit needs
one entry per *page*, which is a chain of translations per frame and a different structure. Until
that exists the clock is a clock and not an approximation of one.

That structure would also have to answer the two machines differently. On x86-64 the processor sets
`mAccessed` and clearing it costs a shootdown. On aarch64 a cleared access flag makes the next touch
*fault*, which is why `Pte` sets it to one and says outright that the kernel never ages a page this
way -- so aging there costs a fault per swept page per sweep.

**Only pager-sourced pages are droppable.** A zero-sourced page has nowhere to go and a
fixed-source page was never the kernel's. Anonymous memory is not dropped -- it is compressed in
place, which gives the frame back and keeps the page, and is `kernel/memory/compression.md`. What is
still not here is anywhere to write a page to.

This is also what lets a file system collect. A cached file can be dropped when nothing holds a
channel to it and the kernel has dropped its pages, and the second half of that is what does not
exist yet -- which is why nothing in `library/filesystem` is ever destroyed today.

## Writing

A supplied page is mapped read-only even in a writable mapping. The first write faults, and that
fault posts a `kPager/kWrite` for the range -- which is where a format allocates backing store,
extends a FAT chain, or refuses because the volume is full, **before** the write is allowed to
happen. Then the page becomes writable and the slot becomes dirty. Discovering at writeback time
that there was nowhere to put the bytes is the failure mode this avoids, and it is the reason the
fault is asked rather than assumed.

The run walk is the read path's, and the state it looks for is the only difference: a read miss
gathers pages that are not there, and a write miss gathers pages that are there and have not been
asked about. So a write to a file costs one message per sixteen pages, the same as reading it does.
A reader is never held up by it, because the page is present the whole time the question is
outstanding -- which is the difference between this wait and the one a missing page causes.

The three flags this needs fit in the slot beside the frame. Every state that is not a page has bit
zero set, so a present page has eleven bits free below its address, and dirty, backed and
being-asked-about are three of them. A slot is still eight bytes.

**A refusal belongs to the request and not to the page.** `pagerRefuseWrites` wakes the faulter with
an error and leaves the slot exactly as it was, because a volume that is full now may not be later;
the faulter carries that error out rather than starting over, which is the one thing in the fault
path that is not re-read after a wait. A page that remembered it had been refused would ask the same
question for ever.

### Writeback is pulled, never pushed

`pagerCollectPages` is the mirror of `pagerSupplyPages`: the kernel copies the dirty pages of a range
into a staging pageset the pager already owns, and answers with a bit per page saying which it took.
That is the whole of what the kernel knows about writing bytes down.

Copying out rather than letting the pager map the file and read it, which is what an earlier draft of
this said. The pager already has a buffer a block driver can be pointed at, so the copy lands where
the write was going anyway -- and there is then no rule needed about holding pages present for the
length of a request, and no pager mapping a pageset it is itself the pager for.

Each page is cleaned, then write-protected through the reverse map, then copied. That order is what
makes it need no waiting: a write that lands before the protection is taken is one the copy still
catches, and one after it faults, asks again, and dirties the page again.

**The backing is dropped along with the dirt.** A collected page goes back to asking before it may be
written, which costs one request per run per flush for a page still being written -- and in exchange,
what the pager has granted and not yet collected is exactly the set of pages that may be dirty. There
is nothing else for a pager to track and nothing for it to scan.

**And the kernel never starts a writeback.** The sweep passes over a dirty page rather than asking
for it to be written, because asking means allocating a request at the one moment the system is short
of memory. So there is no `kFlush`: the pager flushes at its own flush points and on a timer of its
own, and a dirty page is simply not reclaimable until it does.

`pagesetResize` grows a pageset, which is what a file that grew needs. Only upwards: a mapping keeps
the window it was given, so pages that went would be addresses inside a window that no longer
resolve, and a file that got shorter is the service reporting a smaller length rather than the cache
losing its pages. Existing mappings do not grow either -- reaching the new pages is a second mapping.

`File` gains `flush` and `setSize`; `Directory` gains `create`, `remove` and `rename`.

Two things a write path has to get right that a read path never has to think about, both of which
the tests found rather than the design.

**A file's length is what setSize was told.** A write request covers whole pages, because that is
what the cache is made of, and the last page of a file runs past its last byte -- so a length taken
from one is a file that grew to a page boundary because something wrote near the end of it.

**A cluster handed to a file is emptied first.** What is in it is whatever was written there before,
which is somebody's deleted file, so handing it over unwritten would be handing that over. The same
write is what makes the part of a file past what anything has written read as zeroes, which is what
growing one promises -- and a file cut short has the pages it no longer covers thrown away, because
the pages know nothing about a length and would otherwise still be holding what the file used to
say.

### Mounting read-only

`FileSystem.mount` takes it as an argument, because it is the caller's decision and not the volume's:
`/Desktop` is the install this machine is running out of, and a system that can overwrite the binary
it is executing is one bad program away from not booting. Probing a volume mounts it, so the access a
mount wants is settled after the fact and can only ever be narrowed.

The service refuses every write path on such a mount. What makes that more than a promise is the
handle: `File.map` hands out a pageset without `kWrite`, and a page arrives read-only however the
window was set up -- so the kernel refuses to place a writable window at all, and a mistake in the
service cannot reach the disk.

## POSIX, briefly

Nothing above mentions a file descriptor, because nothing above needs one. But `open`, `read`,
`write` and `mmap` have to be buildable on it, and they are:

    open()    walk from the root the namespace answers with, File.map(), one vmarMap. Once.
    read()    memcpy from the mapping. No system call.
    write()   memcpy into it, having asked File.setSize first when it runs past the end.
    lseek()   arithmetic on the descriptor.
    mmap()    vmarMap of the descriptor's own pageset for MAP_SHARED,
              vmarAlloc over it for MAP_PRIVATE, which is the copy-on-write
              path vmarAlloc already documents and placeImage already uses.
    stat()    File.map, for the length it reports.
    truncate() File.setSize, and a second vmarMap when the file grew past its pages.
    unlink()  Directory.remove on the directory the walk stopped one short of.
    fsync()   File.flush.

The root is the namespace's own rather than one the process was handed, which is the one thing here
that is still ambient: a program reaches files because it can open "vfs" by name. Handing a root
over at process creation is what makes a container a process given a different one, and it is a
bootstrap handle beside the service registry rather than anything above this line changing.

There is one obstacle and it is a layering one. The sysdeps live in `libbase.so` and the RPC stack
is linked above it per program, so a sysdep cannot reach an executor or a Cap'n Proto client. The
answer is the one `__desktop_processVmar` already uses for the same shape: a small table of
function pointers in `<base/files.h>` that `library/base-cpp/files.cpp` installs from a static constructor,
and which a program that links none of it leaves empty. Those programs keep the `ENOSYS` they
always had.

Two things that only showed up once it was running, both of them the C library asking the same
question of a descriptor that is not a file:

- **The console has to answer `seek`.** stdio asks it of every stream to decide whether to buffer by
  position, and `ESPIPE` -- not seekable -- is a different answer from `EBADF`, which is a stream it
  stops writing to. The three descriptors a program starts with are not reached through the
  descriptor table at all, so the table has to say so rather than not know them.
- **And `fstat`.** A console reported as a regular file of no length is one stdio would try to seek,
  so the table reports a kind and not only a size.

A file library that answers for descriptors it does not own is the price of the C library treating
them all alike, and it is a small one.

## One thread at a time

`library/base-cpp/files.cpp` holds one executor for the process and every operation drives it. Two
threads running it at once take each other's replies, and the failure is not a crash: a concurrent
`open()` of a file that is there reports `ENOENT`, and two writes interleave mid-line. Nothing had
threads doing file I/O until the CPython port -- which releases its interpreter lock around a read
-- so nothing had found it.

There is now one lock over the whole of it, taken by each of the functions the `FileOperations`
table names and held for the length of the operation. It is at that boundary rather than inside
`Files`, because two of its methods are written in terms of others -- `open()` is `openAt()`,
`measureAt()` is `measure()` -- and a plain mutex taken twice by one thread is a deadlock. Every
entry from the C library arrives through exactly one of those functions, so that is where "one
operation" is defined, and recursion inside it is then free rather than something each method has
to know about.

Coarse on purpose. Each operation is already a round trip to a service, so this serialises what was
serial anyway; the alternative, an executor and a client per thread, collides on the transaction
space a shared client hands out, which `ports/zsh/launcher.cpp` already documents for two servers
on one endpoint.

**What must not be held across a wait is a wait for bytes.** A reader blocked on an empty stream
while holding this would stop every other descriptor in the process, so anything that waits for
something to arrive -- a pipe, when there is one -- has to do its waiting outside the lock rather
than inside it.

## What is not here

Named so that their absence is a decision rather than an oversight.

**Swap.** Nothing writes a page anywhere. Anonymous memory is compressed in place instead, which is
`kernel/memory/compression.md` and is not this: there is no device and nothing is written down. A
real swap device is still a fourth source whose fetch goes to it, which is the same shape as a file
and is why it stays a matter of writing it rather than of rethinking anything.

**Zero-copy DMA.** A device reads and writes by physical address, there is no IOMMU on either
machine, and an ordinary pageset's pages are neither contiguous nor knowable from user space. So a
block transfer bounces through the contiguous pool the Device Manager minted, and that copy is the
last one in the path. Removing it needs `pagesetPin` behind a System right a driver manifest
grants, a pin count in the slot so a pinned page is not reclaimed, and a scatter-gather descriptor
chain in the driver. Worth doing and not first.

**A registered buffer.** `drivers/block.capnp` already names this: a handle moves when it is sent,
so a caller that transfers repeatedly duplicates its buffer every time and pays a system call for
it. The shape that avoids it is a buffer registered once and named by later calls. Demand paging
makes the block layer's callers repeat far more than they do now, so this becomes worth having --
but it is a change to the block class, not to what a file is.

**A dentry cache.** Every `openDirectory` re-reads the directory and mints a new server. Directory
contents are a much smaller thing to cache than file contents and the mechanism is not shared with
any of the above, so it waits until something is slow because of it.

**Mandatory locking, atime, and holes.** No `flock`, nothing records when a file was read, and a
sparse file's holes are pages the format says are zero rather than a state the pageset knows
about.

**Hot-plug beyond USB.** Volumes on a USB bus appear and disappear, and a mount point is withdrawn
with its volume and free for the next one to take by name. Every other bus is still a boot snapshot:
the firmware device table is not re-read and PCI is not rescanned. The partition layer's own note
about mount point names being stable only while labels are unique is the first thing that has to be
fixed when they are not.

## Phases

| | | |
|---|---|---|
| 0 | This document | done |
| 1 | Concurrency: a staging pool, several block transfers in flight | done |
| 2 | One pageset, three sources; the slot shrinks to eight bytes | done |
| 3 | Faults in runs; mapping ahead; `touch` may wait | done |
| 4 | `library/filesystem` and the `Format` contract; `File.map`; one pageset per file | done |
| 5 | The Loader runs a program off a volume, through the namespace | done |
| 6 | Probe-based mounting; `fat` and `archive` as separate services | done |
| 7 | POSIX: a descriptor table, `open`/`read`/`seek`/`close`/`stat`, file-backed `mmap` | done |
| 8 | Reverse mappings: supply moves, and pages can be reclaimed | done |
| 9 | Writing | done |
| 10 | Pinning and scatter-gather transfers | |

Phase 1 is first and is not part of the model, because everything after it makes the problem it
fixes worse. There are three places today where a second concurrent request is answered
`kNotReady` -- a mount's one staging buffer, a device's one outstanding transfer, and a service's
one thread -- and demand paging turns one sequential reader into as many faulters as it has pages.
A faulting thread has no sensible way to retry, so those have to become queues before anything
faults.

Phase 2 is the one everything else is shaped by. Phases 4 through 6 are the file system side and
can be read as one piece of work split where it can be committed. One pageset per file is inside 4
rather than after it, because keying the cache on what the format calls a file is simpler than not
doing so: the alternative is a pageset per open channel, which is a second thing to take out. Phase 7 is independent of 8 and
could be done either way round; it is written first only because a descriptor table is what makes
the cache easy to put under load, and 8 is what the load then needs.
