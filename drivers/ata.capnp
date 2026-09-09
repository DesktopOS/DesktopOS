@0xb7d2f4e1a9c3568d;

using Rpc = import "/base/rpc/desktop.capnp";

# One port of an ATA host controller, as the controller gives it to a disk driver.
#
# The controller knows a port has something on it and how fast the link came up; it does not know
# what the attached device is, because that is the ATA command set and the command set is the disk
# driver's. So this carries a command rather than a read: the fields are the ones a host-to-device
# register FIS has, and the controller assembles the FIS, points the engine at its own DMA memory
# and reports what came back.
#
# The command is structured rather than a FIS of the driver's own bytes. A driver that could hand
# over the whole frame could set the FIS type, the port multiplier port or the C bit, none of which
# are its to choose, and the controller would be programming its engine with fields it never read.
interface AtaPort {
  # Whether the device answers the packet command set rather than the register one, how fast the
  # link negotiated in generations (1, 2 or 3 for 1.5, 3 and 6 Gb/s), and the largest byte count one
  # command can move -- which is the controller's own transfer memory and not a property of the
  # device.
  info @0 () -> (packet :Bool, linkSpeed :UInt32, maximumTransfer :UInt32);

  # One non-queued command. `lba`, `count` and `features` are the register fields of the same
  # names; `device` is the drive/head register, which carries the LBA bit and, for a 28-bit
  # command, the top four address bits.
  #
  # Data moves through the controller's DMA memory, so `buffer` is an ordinary pageset and never
  # reaches the device. `length` beyond `maximumTransfer` is refused rather than truncated: a
  # command's transfer length is in its own registers, and a controller that shortened one would be
  # reporting a device error the device did not make.
  #
  # `transferred` is what the engine counted, which for a device that ended early is less than
  # `length`.
  #
  # A command the device failed answers kUnexpected and carries nothing else: a failed reply is a
  # status and no payload, so the task file registers cannot come back through one. The controller
  # reports them where it read them instead, which is also the only place they mean anything
  # without the port's state beside them. kTimedOut is a device that did not answer at all, and
  # kCanceled a port that has gone.
  command @1 (command  :UInt8,
              features :UInt16,
              lba      :UInt64,
              count    :UInt16,
              device   :UInt8,
              buffer   :UInt32 $Rpc.handle(pageset),
              offset   :UInt64,
              length   :UInt32,
              writing  :Bool)
          -> (transferred :UInt32);
}
