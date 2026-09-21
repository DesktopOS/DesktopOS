# Files, paging and the namespace

A regular file is exposed as a pageset and a byte window. Clients map it and access
its pages; the kernel caches those pages and asks a user-space filesystem service
to supply missing contents. Multiple opens of an inode share its cached pageset.

```text
Vfs.root -> Directory.open -> File.map -> pageset + offset + size
                                             |
                                         memory fault
                                             |
                         kernel pager request -> filesystem -> block device
                                             |
                                      pagerSupplyPages
```

[filesystem.capnp](filesystem.capnp) defines file and directory operations.
[format.h](../user-include/filesystem/format.h) defines the filesystem implementation
API. Refer to these declarations for exact fields and methods.

## Pagesets and faults

A `Pageset` has one of three sources:

- Zero: anonymous pages created on demand, with optional volatile or compressed state.
- Fixed: a physical range such as the boot archive, device registers or contiguous DMA.
- Pager: pages supplied by a service through a kernel pager object.

The source controls how a missing page is produced. Shared slot and mapping machinery
handles allocation, dirty state and reclamation. Fixed ranges compute addresses
without a per-page slot table.

On a pager miss, the kernel groups a run of missing pages into a request and marks
them pending. Other faults in that run share the request. The port packet uses
request-owned storage rather than requiring queue allocation. Supply, failure and
detach wake waiters, which retry against current mapping state. A refused write
carries its error back to the waiter without making the page permanently failed.

The mapping can install translations for already-present pages ahead of the fault.
Pager supply moves frames from the staging pageset after revoking its old mappings;
the emptied source offsets can produce fresh zero pages on later access. Pager
reply operations allocate completion storage before changing page slots, so
recording a completion cannot fail after page ownership has transferred.

Syscalls validate user pointers through `AddressSpace::touch`. Ordinary callers may
wait for paged data. A thread serving pager requests must not wait on its own pager;
its staging memory must also remain usable without recursive pager work.

## Filesystem services

`library/filesystem` implements the common file and directory servers, pager loop,
per-inode cache, staging pools, writeback and block reader. A format supplies probing,
directory records, metadata and storage operations.

`Format::extent` returns a device block and a consecutive byte length. Block zero
with nonzero length denotes a hole; zero length ends the file. The fill path leaves
holes zeroed and continues to later extents. Compressed files use `Format::fetch`
to produce bytes instead. See [storage.md](storage.md) for desktopfs compression.

Separate staging and metadata-read pools avoid a fill holding the only buffer that
its format needs to read metadata. Concurrent requests wait for available buffers
rather than failing merely because another transfer is in flight.

ArchiveFs returns a window into the boot archive's existing pageset. Payloads are
page aligned and padded with zeroes. Disk files use their own pager-backed pagesets.
Both forms return an offset and byte size, so clients need no archive-specific path.

There is no `File.read` RPC. libc reads regular files by copying from their mappings.
Terminals and pipes instead expose [Stream](console/console.capnp), which is not
mappable.

## Namespace and mounting

`Vfs.root` returns a directory capability. The client walks paths one component at
a time, including symlinks, in `library/base-cpp/vfs.cpp`. VFS also reports mounts;
it is not limited to the root method. The default root is obtained by opening the
`vfs` service. Per-process roots are a possible isolation extension, not an existing
container implementation.

Filesystem manifests declare a `filesystems` key. VFS asks candidate services to
probe a source; the first successful probe supplies the mount. Names in the manifest
identify formats for configuration and diagnostics; they are not disk signatures.
Probe results are retained for mounting rather than discarded and reread.

The Loader uses archive images for bootstrap and namespace files after the system
volume is available. Both feed the same image-placement machinery.

## Reverse mappings and lock order

Pagesets track mapping reservations separately from their page slots. Registrations
are per reservation because its spans can split and move. A stale registration for
a reservation that no longer maps an offset is harmless and removed at teardown.

A reverse-map walk copies referenced mappers under the list lock, releases that lock,
and then takes each address space's region lock. It must never retain the reverse-map
lock while acquiring a region lock. Allocation for the snapshot occurs outside the
spinlock.

Revocation matches the physical frame, not just the offset: a concurrent fault may
have installed a different frame at the same offset. Reclamation removes the old
frame from its slot before revoking translations and freeing it. A concurrent fault
can fetch a replacement; there is no separate reclaim-wait state.

The reclaim cursor rotates through slots without page-age information. Ordinary
anonymous contents cannot be discarded; volatile contents can be, and other
anonymous pages can be compressed. See [memory.md](../kernel/memory/memory.md).

## Writes and durability

A supplied file page initially maps read-only. The first write sends a pager write
request so the format can allocate backing storage or refuse the operation before
the mapping becomes writable. Grants and dirty state are tracked per page.

`pagerCollectPages` copies dirty pages into the pager's staging pageset and returns
a bitmask of collected pages. Collection clears dirty/backing state, write-protects
mappings and copies contents. A write after protection faults and dirties the page
again. The pager can then issue block writes without mapping its own paged file.

The kernel does not initiate writeback. Dirty pages are skipped during reclamation;
the filesystem flushes on explicit requests and its timer. Device flushes provide
the ordering required by a format's commit protocol.

Three explicit requests exist, at three scopes. `File.flush` is one file, which is
what `fsync` reaches. `FileSystem.flush` is one volume: every open file's dirty
pages, the format's commit, then one device barrier rather than one per file. A
read-only mount succeeds with nothing to do. `Vfs.flush` is every volume in the
namespace, which only the namespace can ask because only it holds the mount table;
it counts the mounts that would not go rather than stopping at the first, and is
what the shutdown sequence in [power.md](power.md) uses.

`FileSystem.unmount` is not a flush. It is a surprise removal: cached pages are
revoked rather than written back, because a device that has already gone cannot
take them. A volume being stopped rather than pulled is flushed first.

`File.setSize` controls byte length independently of page-sized write grants.
`pagesetResize` grows backing capacity but does not enlarge existing mappings.
Truncation discards obsolete cached data and clears tail bytes so regrowth does not
expose old contents. Newly allocated storage must be initialized before exposure.

Read-only mounts refuse mutation operations and return pageset handles without
write rights. Format-level read-only state, such as a sealed desktopfs volume,
cannot be widened by a caller's mount request.

## libc descriptors and concurrency

`libbase` declares `FileOperations`; `libbase-cpp` installs the implementation.
Programs without it receive unsupported-operation errors for file facilities.
Regular-file reads and writes use mappings, seeking updates an offset, and `fsync`
requests `File.flush`. `MAP_SHARED` maps the file pageset; `MAP_PRIVATE` uses
copy-on-write. Standard streams are ordinary descriptor entries and return their
actual kind through `fstat` and terminal queries.

The process-wide file executor and descriptor table are serialized at the operations
table entry points. Internal methods can call each other without recursively taking
the lock. In-process pipe waits release the table lock so another thread can supply
bytes or consume buffered output. This does not make a general Executor thread-safe.

## Removal and limitations

USB removal withdraws mounts, cancels I/O and detaches their pager-backed mappings.
Existing operations fail with `kCanceled`; dirty state is discarded because the
medium is gone. See [storage.md](storage.md) for essential-volume behavior.

Open-file lifetime does not provide POSIX unlink-while-open semantics: removing a
file releases its storage. Callers needing temporary open data must account for this.
Runtime link creation, cross-directory rename, hard links, atime and file locking
remain unsupported. Sparse holes are supported by desktopfs.

Block I/O still copies through driver DMA buffers. Direct DMA into file-cache pages
would require pinning, lifetime rules and scatter-gather support. Registered block
buffers could also avoid transferring a duplicated handle for every request. Neither
extension is part of the current file protocol.
