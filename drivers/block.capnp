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

interface Block {
  # `discards` says whether the device accepts `discard`.
  info @0 () -> (blockSize :UInt32, blockCount :UInt64, readOnly :Bool, medium :Medium,
                 discards :Bool);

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

  # Bulk I/O between `count` blocks at `block` and an allocated buffer, starting `offset` bytes
  # into it. The returned count may be short; retry the remainder as needed. kNotFound names no
  # buffer this connection holds, and kOutOfBounds a range past the end of the buffer or the
  # device.
  read @1 (block :UInt64, count :UInt32, buffer :UInt32, offset :UInt64) -> (transferred :UInt32);

  write @2 (block :UInt64, count :UInt32, buffer :UInt32, offset :UInt64) -> (transferred :UInt32);

  # Flushes prior writes to durable storage for the whole underlying device, including when
  # called through a partition. Filesystem commit ordering depends on this barrier.
  # The current Reader treats kNoCall as success; other failures prevent commit. Drivers must
  # not use kNoCall to conceal a failed flush on a device with pending volatile writes.
  flush @3 () -> ();

  # Tells the device that `count` blocks at `block` hold nothing the caller will read, so a device
  # that maps blocks to storage, as a solid-state drive does, can stop preserving them. It is
  # advice: the device may keep them. Until written again, a discarded block reads as unspecified
  # contents, which may be zeroes, what it held, or anything else.
  #
  # The returned count may be short; ask again for the rest. Nothing orders a discard against a
  # transfer of the same blocks that is in flight at the same time, so a caller must not overlap
  # the two. kNoCall from a device whose info reports `discards` false, which a read-only one
  # does; otherwise kInvalid for zero blocks and kOutOfBounds for a range past the end.
  discard @6 (block :UInt64, count :UInt64) -> (discarded :UInt64);
}
