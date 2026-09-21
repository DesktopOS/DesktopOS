@0xb4f1a0c9e35d7268;

using Rpc = import "/base/rpc/desktop.capnp";

# One device, as the Device Manager offers it to a driver.
#
# Everything here is already in the device table, which the Device Manager read and the driver
# cannot: a driver holds no system authority of its own and could not make a pageset over those
# registers if it knew where they were. So this is what the manager found, said again in terms of
# the handles it is sending beside it.
struct Device {
  # Where in the device table this came from, and what the firmware called it. Neither means
  # anything to a match; they are what a diagnostic says to name the device a driver is talking
  # about.
  node @0 :UInt32;
  name @1 :Text;

  # Ordered most specific first, as the firmware gave them. A driver that serves more than one kind
  # of device reads these to know which it has.
  identifiers @2 :List(Text);

  # The registers, as a physical address and as a window within the pageset sent beside this.
  #
  # The two are not the same number. A pageset begins on a page and a device does not have to: the
  # virt board packs eight virtio-mmio transports into one page, so seven of every eight begin part
  # way through one. `registerOffset` is where in the mapping the device actually starts, and a
  # driver that maps the pageset and ignores it is a driver reading somebody else's registers.
  registerAddress @3 :UInt64;
  registerOffset @4 :UInt64;
  registerSize @5 :UInt64;

  # The line the interrupt sent beside this stands for. A device with none sends no handle and this
  # is zero.
  interruptNumber @6 :UInt32;

  # The physical address of the memory sent beside this, and how much of it there is. A device reads
  # and writes by physical address and there is no IOMMU on either architecture to translate one, so
  # this is what a driver writes into a descriptor.
  dmaAddress @7 :UInt64;
  dmaSize @8 :UInt64;

  # All firmware-described windows. The first is the one carried by registerAddress/registerSize;
  # later entries let a bus driver see outbound windows without receiving handles for them.
  registers @9 :List(Region);

  # Active firmware scanout; width zero means absent. Its aperture is registers[0].
  framebuffer @10 :FramebufferLayout;

  # The I/O ports the firmware said this device decodes, on a machine that has an I/O space.
  #
  # Numbers rather than a handle, because permission to reach a port is not an object: a driver
  # holding `io-ports` in its manifest calls ioPortsGrant with what it reads here, and the manager
  # has nothing to mint on its behalf. Empty on aarch64, which has no I/O space, and for a device
  # published by a bus whose children decode no ports.
  ports @11 :List(PortRange);

  # Which part of PCI configuration space registers[0] represents. Zero for a non-PCI bus and for
  # the ordinary single-segment, bus-zero case.
  pciSegment @12 :UInt16;
  pciStartBus @13 :UInt8;
}

struct FramebufferLayout {
  width @0 :UInt32;
  height @1 :UInt32;
  stride @2 :UInt32;
  bytesPerPixel @3 :UInt32;
  redMask @4 :UInt32;
  greenMask @5 :UInt32;
  blueMask @6 :UInt32;
  reservedMask @7 :UInt32;
}

# One register window of a device a bus driver found.
struct Region {
  address @0 :UInt64;
  size @1 :UInt64;
  busAddress @2 :UInt64;
}

# One run of I/O ports a device decodes.
struct PortRange {
  base @0 :UInt32;
  count @1 :UInt32;
}

# One device, as somebody asking what this machine has is told about it.
#
# Not the Device struct above, which is what a *driver* is handed: that one comes with handles
# beside it -- a pageset over the registers, an interrupt, a run of contiguous memory -- and having
# it is authority over the device. This is the same facts with nothing sent alongside, so asking
# what is on the machine does not hand out the machine.
struct DeviceSummary {
  # What the manager calls it, which is what DeviceRegistry.open takes: "block/0", "keyboard/0".
  name @0 :Text;

  # The class its driver's manifest declared, and what the firmware called the device. The first is
  # what groups devices; the second means nothing to a match and is what a diagnostic says.
  class @1 :Text;
  firmwareName @2 :Text;

  # Ordered most specific first, as the firmware gave them.
  identifiers @3 :List(Text);

  # The service name of the driver that took it.
  driver @4 :Text;

  # Where the firmware said its first register window is, and the line it raises. Zero for a device
  # that has neither, which a device published by a bus rather than by firmware can be.
  registerAddress @5 :UInt64;
  registerSize @6 :UInt64;
  interruptNumber @7 :UInt32;
  hasInterrupt @8 :Bool;
}

# What a bus driver says back to the manager: here is something on my bus.
#
# This is the one thing a driver tells the manager rather than the other way round, and it exists
# because a bus is a device whose children only it can see. Nothing outside a PCI bus driver can
# read configuration space, so nothing else can know that a function is there, what it is, or where
# its registers were assigned -- and a device nobody published is a device no driver can be given.
#
# The published device joins the table's own devices and is matched the same way, against the same
# manifests, by the same rule. A driver does not know or care whether the device it was handed came
# out of firmware or out of a bus.
interface DeviceManager {
  # A register window of the device this channel was created for, beyond the first.
  #
  # bind carries one, because handles travel positionally against named fields and a list of them is
  # not expressible. A device with more than one window is therefore asked, one call per window --
  # which a PCI function is, always: its first window is its configuration space and its base address
  # registers follow.
  #
  # kOutOfBounds is an index the device does not have. The channel is the device, so there is nothing
  # to name and no way to ask about somebody else's.
  region @1 (index :UInt32) -> (pages :UInt32 $Rpc.handle(pageset), offset :UInt64, size :UInt64);

  # A line for a device that raises its interrupt by writing a message, and what it has to write.
  #
  # bind carries a wired interrupt when the device has one. A PCI function does not: its pin would
  # have to be routed through tables neither firmware description publishes, so it sends a message
  # instead -- and the vector for one is the kernel's to allocate, which needs authority a driver
  # does not hold. So the driver asks, and programs its own MSI-X capability with the answer.
  #
  # kNoCall on a machine with no message interrupts.
  messageInterrupt @2 () -> (interrupt :UInt32 $Rpc.handle(interrupt),
                             address   :UInt64,
                             data      :UInt32);

  publish @0 (parent          :UInt32,
              name            :Text,
              identifiers     :List(Text),
              registers       :List(Region),
              interruptNumber :UInt32,
              interruptFlags  :UInt32,
              # PCI requester, or 0xffffffff when this is not a PCI function.
              messageRequester :UInt32,
              # The host bridge's PCI segment and first bus. Zero for devices that are not PCI
              # host bridges and for the ordinary single-segment, bus-zero case.
              pciSegment       :UInt16,
              pciStartBus      :UInt8,
              # The I/O ports this device decodes, for a bus whose children have any. A PCI bus
              # publishes none -- a function's I/O base address registers are not something a
              # program can be handed -- but an ACPI namespace describes them, and the legacy
              # devices that are reachable no other way are described nowhere else.
              ports           :List(PortRange),
              # The bus-specific channel the eventual class driver talks to.
              transport       :UInt32 $Rpc.handle(channel))
          -> (deviceId :UInt64);

  # Said once, by a bus that has published everything it is going to.
  #
  # A bus answers the bind that gave it its bus before it enumerates, because the manager is inside
  # that bind and cannot take a publish until it returns. So what a bus publishes arrives after the
  # manager has already walked past it, and a binding pass that stopped at the end of the list it
  # started with would stop before a disk on a PCI bus had ever been offered to anybody. This is
  # what the pass waits for instead.
  enumerated @3 () -> ();

  # Withdraws one child previously published through this particular bus channel. A device id from
  # another bus is refused even if guessed.
  remove @4 (deviceId :UInt64) -> ();
}

# What a driver answers so that devices can be given to it.
#
# A driver is a service like any other, so nothing new starts one: the Device Manager opens the name
# its manifest declares, the Loader starts it if it was not running, and this is what the manager
# speaks on the channel that comes back.
interface DriverProvider {
  # Attempts to bind a device. kNotFound declines it and lets the manager try another
  # matching driver. A declining driver must close the transferred handles.
  # The returned channel speaks DeviceProvider and is retained by the manager.
  # Bus drivers receive a `manager` channel granting permission to publish devices.
  bind @0 (device     :Device,
           registers  :UInt32 $Rpc.handle(pageset),
           interrupt  :UInt32 $Rpc.handle(interrupt),
           dma        :UInt32 $Rpc.handle(pageset),
           manager    :UInt32 $Rpc.handle(channel),
           transport  :UInt32 $Rpc.handle(channel))
       -> (provider :UInt32 $Rpc.handle(channel));
}

# What the Device Manager says to a driver when somebody opened one of its devices.
#
# The same shape as the Loader's Provider, for the same reason: a channel is point to point and has
# no third party, so a driver does not listen for callers, it is told about them and is handed the
# end each one will speak on.
interface DeviceProvider {
  connect @0 (client :UInt32 $Rpc.handle(channel)) -> ();

  # The device disappeared. Stop new work, cancel what is outstanding and answer once no operation
  # can still touch it.
  detach @1 () -> ();
}

# The directory of devices, which is what everything else in the system talks to.
#
# Reached by opening the service name `devices`, so every program can ask through the one channel it
# was created holding.
interface DeviceRegistry {
  # The devices of a class, by name. An empty class names all of them.
  list @0 (class :Text) -> (devices :List(Text));

  # A channel to the device under this name, speaking whatever interface its class defines.
  # kNotFound is a name no bound device answers to.
  open @1 (name :Text) -> (device :UInt32 $Rpc.handle(channel));

  # Offer every device still unbound to every driver, rather than only to the drivers the boot
  # archive carries. It answers with how many devices are bound in total.
  #
  # The pass this manager runs at startup is over the archive's drivers alone, because a driver the
  # archive does not carry cannot be started until the system volume is mounted. This is what the
  # Loader calls once it has one, and it is idempotent: a device already offered to a driver is not
  # offered to it again, so calling this twice costs a walk of the list and nothing else.
  rescan @2 () -> (bound :UInt32);

  # A lossless membership watch. Generation zero returns immediately; otherwise the call waits
  # until membership changes and returns a full snapshot, so a slow watcher cannot miss events.
  watch @3 (class :Text, generation :UInt64) -> (generation :UInt64, devices :List(Text));

  # The same devices list() names, and what each of them is.
  #
  # A second method rather than fields on list(), because the two are asked for different reasons:
  # a driver or a client looking for something to open wants names and nothing else, and a person
  # asking what this machine has wants the rest. An empty class names all of them.
  describe @4 (class :Text) -> (devices :List(DeviceSummary));
}
