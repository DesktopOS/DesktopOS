@0xa6d1f4837c25be90;

using Gpio = import "/gpio.capnp";
using Rpc = import "/base/rpc/desktop.capnp";

# A pin of a GPIO controller, as a device's node names one (`spien-gpios`, say). The controller is
# named by its path, the name its device is published and bound under, so a driver finds it among the
# `gpio` class's devices. One that is part of another device, as the SMC's is, goes by that one's.
struct DevicetreePin {
  controller @0 :Text;
  pin @1 :UInt16;
  activeLow @2 :Bool;
}

# What a pin has to be connected to for a device to work: a function of the controller's own
# numbering, zero being the plain GPIO.
struct DevicetreePinFunction {
  controller @0 :Text;
  pin @1 :UInt16;
  function @2 :UInt8;
}

# A device under another one, which only the other one's driver can reach, such as one on an SPI bus.
struct DevicetreeChild {
  # Its path, which is unique, and its identifiers, most specific first, as devices are matched by:
  # none for one that only describes part of its parent, such as a sensor.
  name @0 :Text;
  identifiers @1 :List(Text);

  # The first cell of its reg, its address on the bus: a chip select, on SPI.
  address @2 :UInt32;
}

# One device's node in the devicetree, for its driver: the transport of every device the Devicetree
# service publishes. It describes and powers that node and what the node refers to, and nothing else.
# See services/devicetree/devicetree.md.
interface DevicetreeNode {
  # A property's bytes, as they are in the tree, where numbers are big-endian cells of 32 bits.
  property @0 (name :Text) -> (present :Bool, value :Data);

  # Turns on the power domains the node names, and before each the ones it depends on, and replies
  # once they are on. A driver calls it before it touches the device's registers: a processor that
  # reads those of a device without power stops. Succeeds for a node that names none.
  #
  # Nothing turns a domain off. kTimedOut if one did not come on, and kNotFound for a domain the
  # service does not know how to drive.
  powerOn @1 () -> ();

  # The functions the node's default pin state asks for (`pinctrl-0`), which the driver has the pins'
  # controller select. Empty for a node that asks for none.
  pins @2 () -> (pins :List(DevicetreePinFunction));

  # Entry `index` of a property that lists pins. kNotFound if there is none.
  pin @3 (property :Text, index :UInt32) -> (pin :DevicetreePin);

  # The device's interrupt, where it is a pin of a GPIO controller rather than a line of the
  # interrupt controller, which bind passes. `present` is false where there is none.
  interrupt @4 () -> (interrupt :Gpio.GpioInterrupt);

  # The frequency of entry `index` of the node's clocks. kNotFound if there is none, or its rate is
  # not fixed.
  clock @5 (index :UInt32) -> (hertz :UInt32);

  # A part of the machine that serves this device alone and has a node of its own, by the property
  # that names it: the mailbox of its coprocessor (`mboxes`), or the filter that says which memory
  # the coprocessor may reach (`apple,sart`), or the PHY of a port (`phys`), or what connects a
  # display's signals to one (`mux-controls`), or where a display says what it needs of memory
  # (`apple,bw-scratch`), or the DMA controller (`dmas`) or clock (`clocks`) of a sound device. Its
  # registers are `regions` windows of this device's from `region` on, and its interrupt, if it has
  # one a driver needs, is number `interrupt`, all to ask the device manager for
  # (DeviceManager.region and interrupt). `node` is its own node. kNotFound if there is none.
  companion @8 (property :Text) -> (region :UInt32, hasInterrupt :Bool, interrupt :UInt32,
                                    regions :UInt32, node :UInt32 $Rpc.handle(channel));

  # Memory the boot loader set aside for this device, by what the node calls it
  # (`memory-region-names`): window `region` of the device's, to ask the device manager for. It is
  # memory rather than registers, and mapped as memory is. kNotFound for a name the node does not
  # have, or a device whose regions are its firmware's alone, which is every one but a Mac's GPU.
  memory @13 (name :Text) -> (region :UInt32);

  # The name of the device port `port` of this one is connected to by the tree's graph (`ports`), as
  # its published device has it: for a Mac's USB controller, the chip that runs the USB-C port it is
  # behind. kNotFound if it is connected to none.
  connected @12 (port :UInt32) -> (device :Text);

  # Resets the device, which has to be powered: everything in its registers is lost, and a
  # coprocessor in it stops. kNotFound for a node that names nothing to reset it with.
  reset @9 () -> ();

  # A value the power chip of a Mac keeps while the machine is off, by what the node calls it
  # (`nvmem-cell-names`), and sets it. Those there are to use, and what each may be set to, are in
  # services/devicetree/devicetree.md#the-power-chip.
  #
  # kNotFound for a name the node does not have, kAccessDenied for any other value, kTimedOut if the
  # chip did not answer and kUnexpected if it did not do as it was told.
  chipValue @10 (name :Text) -> (value :UInt64);
  setChipValue @11 (name :Text, value :UInt8) -> ();

  # What the whole machine is, as its root node's identifiers, most specific first, for a driver whose
  # device is wired another way in each.
  machine @14 () -> (identifiers :List(Text));

  # The devices under this one, and the node of one of them, for the driver to pass on to its own.
  children @6 () -> (children :List(DevicetreeChild));
  child @7 (name :Text) -> (node :UInt32 $Rpc.handle(channel));
}
