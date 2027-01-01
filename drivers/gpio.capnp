@0x9c4e1b7d2a5f3e86;

using Rpc = import "/base/rpc/desktop.capnp";

# An interrupt that arrives on a pin of a GPIO controller, as firmware describes a device's
# connection to one (ACPI's GpioInt). The controller is named by its firmware name, which is also
# the name it is bound under, so a driver finds it among the `gpio` class's devices.
struct GpioInterrupt {
  present @0 :Bool;

  # The controller's absolute namespace path, such as "\\_SB_.GPIO".
  controller @1 :Text;
  pin @2 :UInt16;
  level @3 :Bool;
  activeLow @4 :Bool;
}

# A GPIO controller's pins as interrupts, the levels of input pins, and on some controllers outputs,
# for the drivers of devices wired to them. See drivers/i2c.md.
#
# A controller has one interrupt line of its own, shared by every pin, and finds which pins fired;
# this gives each pin's consumer a notice of its own.
interface Gpio {
  # Configures `pin` as an interrupt, level-triggered or on an edge, active low or high, and enables
  # it. `event` is the consumer's end of an event pair: each time the pin fires, the controller sets
  # kGpioFired (drivers/gpio.h) on it, and the consumer clears it before servicing its device. The
  # end raises kSignalPeerClosed if the controller's driver goes.
  #
  # A pin that fires is masked until `acknowledge`, as a level-triggered line is in the kernel: the
  # consumer services its device, which stops asserting the pin, and then acknowledges. A pin still
  # asserted when it is acknowledged fires again.
  #
  # A claim lasts until `event` is closed. kExists for a pin already claimed, kOutOfBounds for one the
  # controller does not have.
  claim @0 (pin :UInt16, level :Bool, activeLow :Bool)
        -> (event :UInt32 $Rpc.handle(event));

  # Unmasks a claimed pin after its device has been serviced.
  acknowledge @1 (pin :UInt16) -> ();

  # The level a pin's pad reads now, as its configuration leaves it: what the pin is driven to if
  # the pad drives it, otherwise what it receives. Changes nothing, and needs no claim, so a driver
  # can read straps such as a speaker ID that firmware describes with a GpioIo. kOutOfBounds for a
  # pin the controller does not have.
  read @2 (pin :UInt16) -> (level :Bool);

  # Makes a pin an output and drives it high or low, for one that enables or resets a device, until
  # it is driven the other way. kExists for a pin claimed as an interrupt, kAccessDenied for one
  # firmware has locked, kOutOfBounds for one the controller does not have, and kNotFound from a
  # driver whose controller's outputs are firmware's.
  drive @3 (pin :UInt16, high :Bool) -> ();

  # Connects a pin to one of the chip's own functions, numbered as the controller numbers them, zero
  # being the plain GPIO. Fails as `drive` does.
  select @4 (pin :UInt16, function :UInt8) -> ();
}
