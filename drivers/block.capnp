@0xc1e5f4a70b2d8936;

using Rpc = import "/base/rpc/desktop.capnp";

# The block device class: storage addressed in fixed-size blocks, with no notion of what is in them.
# What a block device is, which says nothing about its contents. A partition reports its disk's.
enum Medium {
  unknown @0;

  # Memory the boot loader filled, which is gone when the machine stops.
  memory @1;
  virtio @2;
  ata @3;
  usb @4;
  nvme @5;
}

# Blocks of a device, `count` of them from `block`, in the numbering of the connection naming them.
struct BlockRange {
  block @0 :UInt64;
  count @1 :UInt64;
}

# Blocks to read, `count` of them from `block` in the connection's numbering, into a buffer from
# `offset` bytes into it.
struct BlockSegment {
  block @0 :UInt64;
  count @1 :UInt32;
  offset @2 :UInt64;
}

interface Block {
  # `discards` says whether the device accepts `discard`. `maximumTransfer` is the most bytes one
  # read or write moves, beyond which the count it returns is short, or zero for no limit of the
  # driver's own beyond its buffers'; a caller sizes its requests by it rather than splitting a
  # transfer more finely than the driver would. `model` is what the device calls itself, such as
  # "Samsung SSD 980 1TB", for a person to know it by, in printable ASCII; empty for one that has no
  # name, as a virtual disk and a RAM disk have none.
  info @0 () -> (blockSize :UInt32, blockCount :UInt64, readOnly :Bool, medium :Medium,
                 discards :Bool, maximumTransfer :UInt32, model :Text);

  # Memory to transfer through, which the driver creates and maps once. `buffer` names it in read
  # and write on this connection only, until released or the connection ends; `pages` is the
  # caller's handle to it, a pageset of `size` rounded up to whole pages.
  #
  # The driver creates it rather than taking the caller's so that its copies cannot block or fault.
  # A caller's own pageset could be one its pager never fills, or a revocable one the caller
  # revokes; either would stop the driver mid-copy. `pages` carries
  # every right but kRevoke and kExecute. What the caller can still do with kAlloc and kWrite
  # (discard, offer as volatile, supply its pages to a pager) leaves only zeroes behind, in its own
  # data.
  #
  # A connection holds at most 16 buffers, 4 MB in all, each at most 1 MB: kOutOfBounds past
  # those, and kInvalid for zero bytes. See drivers/block/buffers.h.
  allocate @4 (size :UInt64) -> (buffer :UInt32, pages :UInt32 $Rpc.handle(pageset));

  # kNotFound for a buffer this connection does not hold. A transfer already using it finishes
  # first; the caller's mapping stays valid, but the memory is no longer the driver's to use.
  release @5 (buffer :UInt32) -> ();

  # Bulk I/O between blocks and an allocated buffer. A read names up to 256 segments, each a run of
  # blocks and where in the buffer it goes, so the pieces of a fragmented file come in one call; a
  # driver that runs several commands at once, as NVMe does, reads them together. `transferred`
  # counts the blocks read through the segments in order, all of each before the last reached and
  # the start of that one, and may be short; ask again for the rest. kInvalid for no segments, more
  # than 256, or one of no blocks, kNotFound for a buffer this connection does not hold, and
  # kOutOfBounds for a segment past the end of the buffer or the device: from the first segment,
  # the call's answer, and from a later one, a count short of it.
  read @1 (buffer :UInt32, segments :List(BlockSegment)) -> (transferred :UInt32);

  # A write moves `count` blocks at `block` from the buffer at `offset`. The returned count may be
  # short; retry the remainder as needed, with kNotFound and kOutOfBounds as for a read.
  write @2 (block :UInt64, count :UInt32, buffer :UInt32, offset :UInt64) -> (transferred :UInt32);

  # Flushes prior writes to durable storage for the whole underlying device, including when
  # called through a partition. Filesystem commit ordering depends on this barrier.
  # The current Reader treats kNoCall as success; other failures prevent commit. Drivers must
  # not use kNoCall to conceal a failed flush on a device with pending volatile writes.
  flush @3 () -> ();

  # Tells the device that the blocks of `ranges` hold nothing the caller will read, so a device
  # that maps blocks to storage, as a solid-state drive does, can stop preserving them. It is
  # advice: the device may keep them. Until written again, a discarded block reads as unspecified
  # contents, which may be zeroes, what it held, or anything else. A device that takes several
  # ranges in one command, as NVMe and ATA do, is sent as many of them at once as it takes.
  #
  # `discarded` counts the blocks discarded through the ranges in order: all of every range before
  # the last one reached, and the start of that one. It may be short of them all; ask again for
  # the rest. Nothing orders a discard against a transfer of the same blocks that is in flight at
  # the same time, so a caller must not overlap the two. kNoCall from a device whose info reports
  # `discards` false, which a read-only one does; otherwise kInvalid for no ranges, more than 256,
  # or a range of zero blocks, and kOutOfBounds for a range past the end, all before any is
  # discarded.
  discard @6 (ranges :List(BlockRange)) -> (discarded :UInt64);

  # Opens another connection to the device that reaches only `count` blocks from `block` of this
  # connection's: its block numbers count from there, its info reports `count` blocks and read-only
  # if `readOnly` is set or this connection is, it refuses writes with kAccessDenied when
  # read-only, and flush flushes the whole device as any connection's does. Its buffers are its
  # own, and a driver with several queues serves it on whichever has the fewest connections.
  # `window` names it to closeWindow on this connection.
  #
  # A window opens windows only within itself, so its holder cannot widen it, and at most 4 at
  # once, kOutOfBounds past that; they close when it does. kInvalid for zero blocks, kOutOfBounds
  # past this connection's end, kCanceled once it is closed. The Volumes service opens one for each
  # partition channel it hands out, so a file system's transfers reach the driver directly, and a
  # file system opens one within that for its background transfers; see
  # services/storage.md#block-cache-and-removable-media.
  openWindow @7 (block :UInt64, count :UInt64, readOnly :Bool)
      -> (channel :UInt32 $Rpc.handle(channel), window :UInt32);

  # Closes a window this connection opened: every call on it from then on fails with kCanceled,
  # though a transfer already under way finishes. kNotFound for an id this connection did not open
  # or has closed. A connection's windows close with it.
  closeWindow @8 (window :UInt32) -> ();
}
