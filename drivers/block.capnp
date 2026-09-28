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
  info @0 () -> (blockSize :UInt32, blockCount :UInt64, readOnly :Bool, medium :Medium);

  # Bulk I/O transfers a pageset handle plus an offset. The returned count may be
  # short; retry the remainder as needed. Handles move with each request, so retain
  # a duplicate if the buffer is needed afterward. Registered buffers are unsupported.
  read @1 (block :UInt64, count :UInt32, buffer :UInt32 $Rpc.handle(pageset), offset :UInt64)
        -> (transferred :UInt32);

  write @2 (block :UInt64, count :UInt32, buffer :UInt32 $Rpc.handle(pageset), offset :UInt64)
        -> (transferred :UInt32);

  # Flushes prior writes to durable storage for the whole underlying device, including when
  # called through a partition. Filesystem commit ordering depends on this barrier.
  # The current Reader treats kNoCall as success; other failures prevent commit. Drivers must
  # not use kNoCall to conceal a failed flush on a device with pending volatile writes.
  flush @3 () -> ();
}
