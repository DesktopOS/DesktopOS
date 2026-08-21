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
}
