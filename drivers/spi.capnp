@0x8be3c57d10f4a926;

using Rpc = import "/base/rpc/desktop.capnp";

# One device on an SPI bus, as the controller driver provides it to a class driver.
#
# The channel is bound to one device: the controller fixes the chip select, clock and delays from
# the firmware's description when it publishes the device, so a class driver cannot address anything
# else on the bus. See drivers/i2c.md#spi.
interface SpiDevice {
  # Writes `write`, waits `pause` microseconds, then reads `readCount` bytes, with the device
  # selected throughout. Either half may be empty, but not both. What the device sends during the
  # write is dropped, and zeros are sent during the read.
  #
  # kTimedOut if the controller did not finish, and kInvalid for a length it cannot transfer.
  transfer @0 (write :Data, pause :UInt32, readCount :UInt32) -> (read :Data);

  # The device's node (DevicetreeNode in services/devicetree/devicetree.capnp), which says what else
  # it is wired to: its interrupt and the pins that enable it.
  node @1 () -> (node :UInt32 $Rpc.handle(channel));
}
