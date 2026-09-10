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
frames. Pages that cannot be stored have their mappings restored.

An anonymous pageset can be mapped by several address spaces. Its compression
cannot hold the pages lock while acquiring their region locks:

1. Mark the slot `kCompressing`, retaining its frame.
2. Write-protect existing mappings through the reverse map.
3. Attempt compression.
4. Install the handle only if the slot is still compressing; otherwise discard it.

A concurrent write fault cancels compression and restores the resident slot. Reads
can continue using the frame without write permission. The compressor must confirm
that the slot is unchanged before committing its result.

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
tools/trace-report.py build-aarch64/run.log
```

Compression has its own category so frequent pager events do not consume its trace
capacity. Compare timings only under equivalent workloads and QEMU settings.

`compressSelfTest` runs from `initializeMemory` on every boot and covers the entry
encoding, the codec and store accounting, including that the store gives back every
page it took. The sweep itself is not covered: nothing tests that the reclaim thread
picks candidates and compresses the anonymous memory or pagesets of a live process
under real pressure. The test-suite cases that did were removed on 2026-09-10 for
being intermittent. They raced to hold free memory inside the band between
`LowWater` and the `LowWater / 2` floor below which `compressPages` declines to run,
and any change to how much memory the rest of the system holds moved them out of it.

The store does not compact partially occupied pages, and a page is released only
when its last block is freed. There is no boot option to disable compression and no
page-aging policy to avoid repeated compression of hot memory. These limit both
long-term packing efficiency and direct enabled/disabled performance comparisons.
