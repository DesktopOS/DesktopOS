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
followed by compressed data, with size classes rounded to 64 bytes.

The largest class is 1984 bytes, allowing at least two blocks in a 4096-byte store
page. An all-zero page uses a special handle and no block. A storage failure leaves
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
found by walking its tables. `Vmar::compressSome` holds the region lock, detaches a
small run of mappings and completes TLB invalidation before reading or freeing the
frames. Pages that cannot be stored have their mappings restored. It skips lazily freed
pages, which the sweep frees before compressing anything; see
[memory.md](memory.md#lazily-freed-memory).

An anonymous pageset can be mapped by several address spaces. Its compression
cannot hold the pages lock while acquiring their region locks:

1. Mark the slot `kCompressing`, retaining its frame.
2. Unmap the page from every mapping through the reverse map.
3. Attempt compression.
4. Install the handle only if the slot is still compressing; otherwise discard it.
5. Free the frame.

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

The sweep uses cursors over processes, address spaces and pageset slots. Table walks
skip absent subtrees rather than spending their budget on uncommitted reservations.
Selection does not use page age, so actively used pages may be compressed and then
immediately faulted back in.

## Observability and limits

`sysctl` exposes `memory.compressed`, `memory.store` and `memory.decompressions`.
The first describes the uncompressed size, the second physical store occupancy,
and the third restorations since boot. Use both size counts when evaluating savings.
`free` displays compressed storage when present.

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
page-aging policy to avoid repeated compression of hot memory. These limit both
long-term packing efficiency and direct enabled/disabled performance comparisons.
