@0xd3b7a1c64e2f9058;

using Gpio = import "/gpio.capnp";
using Rpc = import "/base/rpc/desktop.capnp";

# One device on an I2C bus, as the controller driver provides it to a class driver.
#
# The channel is bound to one device: the controller fixes the address and clock from the firmware's
# description when it publishes the device, so a class driver cannot address anything else on the
# bus. See drivers/i2c.md.
interface I2cDevice {
  # Writes `write`, then reads `readCount` bytes, returning them. Either may be empty, but not both.
  #
  # Some controllers cannot hold the bus between the two halves: the AMD MP2 runs them as two
  # transactions, a stop between them rather than a repeated start. Protocols that tolerate a stop
  # there, which HID over I2C does, work on every controller; nothing here promises a repeated start.
  #
  # kTimedOut if the controller did not finish, kInvalid for a length the controller cannot
  # transfer, and kUnexpected if the device did not acknowledge.
  transfer @0 (write :Data, readCount :UInt32) -> (read :Data);

  # The device's address, and its interrupt where firmware gives it one on a GPIO controller's pin.
  # The I2C bus carries no interrupts, so a device that has one is wired to some other controller.
  describe @1 () -> (address :UInt16, interrupt :Gpio.GpioInterrupt);

  # The device's own node in the devicetree, which speaks DevicetreeNode
  # (services/devicetree/devicetree.capnp), for the pins it names. kNotFound from a controller that
  # firmware describes another way.
  node @2 () -> (node :UInt32 $Rpc.handle(channel));
}
