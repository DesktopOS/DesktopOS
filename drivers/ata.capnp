@0xb7d2f4e1a9c3568d;

using Rpc = import "/base/rpc/desktop.capnp";

# One port of an ATA host controller, as the controller provides it to a disk driver.
#
# The controller knows a port has a device and its link speed, but not what the device is: that is
# the ATA command set, which belongs to the disk driver. So this carries commands rather than reads:
# the fields of a host-to-device register FIS, which the controller assembles, pointing its engine
# at its own DMA memory and reporting the result.
#
# The command is structured rather than raw FIS bytes. A driver supplying the whole frame could set
# the FIS type, port multiplier port or C bit, none of which are its to choose, and the controller
# would program its engine with fields it never checked.
interface AtaPort {
  # Whether the device implements the packet command set rather than the register set; the
  # negotiated link generation (1, 2 or 3 for 1.5, 3 and 6 Gb/s); and the largest byte count one
  # command can move, which is the controller's transfer buffer size, not a device property.
  info @0 () -> (packet :Bool, linkSpeed :UInt32, maximumTransfer :UInt32);

  # One non-queued command. `lba`, `count` and `features` are the same-named register fields;
  # `device` is the drive/head register, carrying the LBA bit and, for 28-bit commands, the top four
  # address bits.
  #
  # Data moves through the controller's DMA memory, copied to or from `buffer` at `offset`: one
  # allocate returned, or zero for a command that moves nothing. kNotFound names no buffer this
  # connection holds, and kOutOfBounds a range past its end. A `length` above `maximumTransfer` is
  # rejected rather than truncated: the transfer length is in the command's registers, and a
  # controller shortening it would report a device error the device did not make.
  #
  # `transferred` is the engine's count, less than `length` if the device stopped early.
  #
  # A command the device failed returns kUnexpected with nothing else, since a failed reply carries
  # only a status; the controller logs the task file registers where it read them, the only place
  # they mean anything alongside the port's state. kTimedOut means the device did not respond;
  # kCanceled, that the port is gone.
  #
  # `timeoutMilliseconds` is how long the device has before kTimedOut: zero for the controller's five
  # seconds, and at most thirty, for commands that wait on the medium, such as STANDBY IMMEDIATE or
  # the first command after it, which spins a disk up.
  command @1 (command  :UInt8,
              features :UInt16,
              lba      :UInt64,
              count    :UInt16,
              device   :UInt8,
              buffer   :UInt32,
              offset   :UInt64,
              length   :UInt32,
              writing  :Bool,
              timeoutMilliseconds :UInt32)
          -> (transferred :UInt32);

  # Memory for commands to move data through, which the controller creates and maps once, as
  # Block.allocate does and for the same reason: a disk driver's caller's pageset could block or
  # end the controller's copy, under the lock that admits the port's commands. Ids are this
  # connection's. There is no limit here beyond the 1 MB a buffer may be: the disk driver lends
  # these to its own callers, and limits each of them as Block requires.
  allocate @2 (size :UInt64) -> (buffer :UInt32, pages :UInt32 $Rpc.handle(pageset), size :UInt64);

  # kNotFound for a buffer this connection does not hold.
  release @3 (buffer :UInt32) -> ();
}
