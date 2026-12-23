# Anonymous memory compression

The background memory sweep compresses anonymous pages and returns their original
frames to the physical allocator. A subsequent fault expands the page into a new
frame. Incompressible pages remain resident. This uses RAM only; there is no swap
I/O or user-space pager involved.

See [memory.md](memory.md) for reclaim ordering. Compression is skipped below half
the sweep's low-water mark because storing and restoring pages both require free
memory. Allocation faults reclaim or terminate a process; they do not compress.

## Storage and handles

[compress.cpp](compress.cpp) stores variable-length blocks in physical pages reached
through the direct map. Each page has a 64-byte header describing its size class,
free bitmap, usage count and partial-list links. Blocks contain a two-byte length
and a two-byte stamp followed by compressed data, with size classes rounded to 64
bytes. The stamp is the second since boot the page was stored, modulo 65536, for the
[quick decompression count](#observability-and-limits).

The largest class is 1984 bytes, allowing at least two blocks in a 4096-byte store
page. An all-zero page uses a special handle and no block, keeping its stamp in the
handle's low 16 bits. A storage failure leaves
the source page intact. Compression workspace is static and used by the single
sweep thread, avoiding a large allocation on the kernel stack.

A 36-bit handle encodes the zero marker or a store frame and block index. Anonymous
pagesets store it in a tagged slot. Private VMAR pages store it in a non-present
`Pte::Type::kCompressed` entry, in bits 12–47, with the copied bit preserved.
Never interpret a compressed entry through `physicalAddress()`.

The software PTE type field has no remaining even three-bit value after
`kCompressed`. Adding another software type requires revisiting the encoding on
both architectures. Non-present x86 PTEs retain address-like bits; this encoding
has no dedicated L1TF mitigation.

## Compressing safely

Private anonymous and copy-on-write pages belong to one address space and can be
found by walking its tables. `Vmar::compressRun` holds the region lock, detaches a
run of up to eight mappings and completes TLB invalidation before reading or freeing the
frames. Pages that cannot be stored have their mappings restored. It skips lazily freed
pages, which the sweep frees before compressing anything; see
[memory.md](memory.md#lazily-freed-memory).

The region lock is released between runs. Every fault, system call copy and futex of
the process waits for it, so a run is all one hold covers. A run examines at most 256
entries, so a stretch of pages the sweep skips does not hold the lock for long either.
On a Core i9-9980XE under KVM (`tools/run.py test x86_64 --headless --memory 4G --tests
linux`, with temporary timing around each run, December 20, 2026), the longest hold in
each sweep was 87 to 274 µs, and 816 µs in one sweep while a program on the host and one
in Linux each filled memory.

An anonymous pageset can be mapped by several address spaces. Its compression
cannot hold the pages lock while acquiring their region locks. `Pageset::compressSome`
takes a run of up to eight consecutive pages at a time:

1. Mark each present slot in the run `kCompressing`, retaining its frame.
2. Unmap the run from every mapping through the reverse map (`revokeRun`), with one
   invalidation for each mapping.
3. Attempt compression of each page.
4. Install each handle only if its slot is still compressing; otherwise discard it.
5. Free the frames whose handles were installed.

Any fault on a compressing page, a read as much as a write, cancels compression and
restores the resident slot, so a mapping shows the frame again only if the
compression is abandoned, and nothing maps the frame when step 5 frees it. Leaving
mappings in place read-only would not do: once step 4 installs the handle, a write
fault restores the page into a new frame, and every mapping still showing the old
one would read it stale, or lose the stores made through it, until it was unmapped.
`Vmar::fault` also refuses to re-enable writes through an entry showing a frame
other than the one the pageset holds, and maps the pageset's page in its place.

Every process's first stack is an anonymous pageset the Loader builds, so this
protocol covers the stack every service's executor runs on.

A fault in a pageset mapping also maps the pages after it (`Vmar::mapAhead`), but
stops at a compressed or compressing page instead of restoring it
(`Pageset::faultAhead`), so touching one page does not undo the sweep's work on the
pages beyond it. A fault in a copy-on-write span maps ahead too, read-only, but skips
any page with an entry of its own, since a compressed entry there is the span's private
copy rather than the pageset's page.

## Restoration and selection

`Vmar::fault` checks for a compressed entry before consulting a backing pageset.
For a copy-on-write span, that entry represents the private copy, not the original
file page. It allocates the replacement frame first and frees the compressed block
only after installing the mapping. Allocation failure leaves the stored page
available for retry. Permissions and the copied bit are restored.

Each sweep orders every process's private memory and every anonymous pageset by
[band and the last time it ran](memory.md#process-bands), and compresses from the
front of that order until it has freed what it wanted. Within an address space or a
pageset it resumes from a cursor, so successive sweeps walk all of it rather than
compressing the same first pages. Table walks skip absent subtrees rather than spending
their budget on uncommitted reservations. One sweep examines at most 32768 page table
entries across every address space it walks (`kSweepLook`).

A walk is a pass of a cursor from the lowest address or page to the highest. When a
whole walk took nothing, the sweep leaves that address space or pageset out until
something mapping it runs again. A pageset is also put back when the kernel makes one
of its pages present or writes one. The time a process last ran is accurate to 100 ms,
so one that stopped less than that before a walk began counts as having run since.

There is no per-page age. A process that runs has its pages walked in address order
whatever it used last, so pages in use may be compressed and then immediately faulted
back in; the [quick decompression count](#observability-and-limits) measures how
often.

## Pages that do not compress

A page whose compressed form does not fit the largest class is marked where its entry
is: a software bit of the private page's table entry (bit 11 of an x86_64 entry, bit 58
of an aarch64 one), or a flag in the present pageset slot. A walk passes over a marked
page, and every eighth walk (`kRetryWalks`) tries it again. A page that compresses then
is stored as any other.

The mark stays while the page is used. An entry or slot written again, for a new frame
or a copy, comes without it, but a program writing through a mapping it already has
does not clear it, since nothing sees that store. A page that changes from random to
compressible data is therefore stored at the next retry walk rather than the next walk.
Typical marked pages hold already-compressed data: media, images, archives and
compressed memory inside a [guest](#guests).

## Guests

The sweep does not compress a pageset that a [guest](../guests.md#memory) maps while
the guest runs: until none of its processors has entered it for 10 s
(`Pageset::kGuestIdle`). `Vcpu::enterGuest` records the time of each entry in the
guest's address space, to within 100 ms. A guest a [worker](../../services/vms.md#idle-guests)
has paused stops entering, so its memory is compressed once the host runs short.

A running guest's memory is left to the guest, which its worker asks to
[give memory back](../../services/vms.md#giving-memory-back). Taking one of its pages
would interrupt every processor running the guest and drop what each had cached of
the guest's memory, and would end the [2 MB block](../guests.md#large-pages) the page
was in. The host cannot tell which of a guest's pages it uses, so a page it took would
often be one the guest wanted back at once.

## Observability and limits

`sysctl` exposes these counts:

| Name | Count |
| --- | --- |
| `memory.compressed` | Uncompressed size of the pages stored now |
| `memory.store` | Physical memory the store occupies |
| `memory.compressions` | Pages stored since boot |
| `memory.decompressions` | Pages restored since boot |
| `memory.decompressions.quick` | Pages restored within 10 s of being stored |
| `memory.incompressible` | Pages offered since boot that did not compress |
| `memory.drops` | File cache pages dropped to make room since boot |
| `memory.refetches.quick` | Times a program waited for a file page within 10 s of its being dropped |

Use both size counts when evaluating savings. Quick decompressions out of
compressions measures how often the sweep takes pages that are in use, and quick
refetches out of drops the same for [files](memory.md#the-file-cache). Only the last
65,536 pages dropped are remembered, so a machine dropping more than 256 MB in 10 s
has more quick refetches than it counts. The stamp wraps
every 18 hours, so a page restored a multiple of that after it was stored counts as
quick. Pages stored before the monotonic clock runs, which only the boot self-test
stores, are never counted as quick. `free` displays compressed storage when present.
The `compress` trace category records `quickDecompressions`, `incompressible`, `drops`
and `quickRefetches` with the other store counters each sweep.

```sh
tools/run.py test aarch64 --headless --trace=compress
tools/trace-report.py out/aarch64/test/run.log
```

Compression has its own category so frequent pager events do not consume its trace
capacity. Compare timings only under equivalent workloads and QEMU settings.

`compressSelfTest` runs from `initializeMemory` on every boot and covers the entry
encoding, the codec and store accounting, including that the store returns every
page it took. `keepsStoresThroughCompression` in the test suite drives the sweep
itself. It holds a simulated shortage (`systemSimulateShortage`) between `LowWater`
and the `LowWater / 2` floor below which `compressPages` does not run, adjusting it
as compression frees memory, while threads store into an anonymous pageset and check
that none of their stores is lost, and it reads the pageset's untouched pages back to
confirm the sweep compressed them. Only the pageset protocol is checked directly;
private pages are covered only in that every process survives the sweep compressing
its memory while the test runs.

The store does not compact partially occupied pages, and a page is released only
when its last block is freed. There is no boot option to disable compression and no
per-page age to avoid repeated compression of hot memory. These limit both long-term
packing efficiency and direct enabled/disabled performance comparisons.
