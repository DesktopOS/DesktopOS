@0xc1e5f4a70b2d8936;

using Rpc = import "/base/rpc/desktop.capnp";

# The block device class: storage addressed in fixed-size blocks, with no notion of what is in them.
interface Block {
  info @0 () -> (blockSize :UInt32, blockCount :UInt64, readOnly :Bool);

  # Moves blocks between the device and memory the caller supplies.
  #
  # The buffer is a pageset rather than bytes in the message because a transfer is as large as the
  # caller wants it to be, and copying it through an RPC payload twice would make every read two
  # copies more than it has to be. `offset` is where in that pageset the transfer begins.
  #
  # `transferred` is how many blocks moved, which is fewer than asked for when the request was
  # larger than the driver can do at once. A caller that wants the rest asks again.
  #
  # **The handle moves.** Sending it is giving it away, as it is for every handle in this system, so
  # a caller that will call again duplicates first -- and pays a system call per transfer for it.
  # The shape that avoids this is a buffer registered once and named by these calls afterwards,
  # which is what to add when something does enough of this for it to matter. Nothing does yet.
  read @1 (block :UInt64, count :UInt32, buffer :UInt32 $Rpc.handle(pageset), offset :UInt64)
        -> (transferred :UInt32);

  write @2 (block :UInt64, count :UInt32, buffer :UInt32 $Rpc.handle(pageset), offset :UInt64)
        -> (transferred :UInt32);

  # Does not return until everything already written is on the medium.
  #
  # A device is entitled to report a write complete once it has the bytes and to put them down in
  # whatever order suits it afterwards, so "written" and "durable" are two different things and
  # every ordering guarantee a file system makes needs the second one. A copy-on-write format's
  # checkpoint is the sharpest case: written before the tree it points at, it is a checkpoint
  # naming blocks that hold nothing -- see services/storage.md.
  #
  # It is the whole device, not a range, because that is what the hardware offers. A partition
  # flushing flushes the disk it was cut from and everything else on it.
  #
  # kNoCall is a device with no volatile write cache, and it is a success rather than a refusal:
  # every storage class this speaks to ties the command's existence to the cache's, so a device
  # that has no way to be told to empty one has nothing in one. A caller wanting durability has it
  # already. Any other failure is a flush that was attempted and did not happen, and a format that
  # was ordering writes around it has to stop rather than commit.
  flush @3 () -> ();
}
