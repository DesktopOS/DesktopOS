@0xb4f1a0c9e35d7268;

using Rpc = import "/base/rpc/desktop.capnp";

# One device, as the Device Manager offers it to a driver.
#
# Everything here comes from the device table, which the manager can read and the driver cannot: a
# driver has no system authority and could not create a pageset over the registers even knowing
# their address. So this restates what the manager found, in terms of the handles sent with it.
struct Device {
  # The device table index and the firmware's name for the device. Neither affects matching; they
  # identify the device in diagnostics.
  node @0 :UInt32;
  name @1 :Text;

  # Most specific first, as the firmware listed them. A driver that serves several kinds of device
  # reads these to learn which it has.
  identifiers @2 :List(Text);

  # The registers, as a physical address and as a window within the accompanying pageset.
  #
  # The two differ. A pageset starts on a page boundary but a device need not: the virt board packs
  # eight virtio-mmio transports into one page, so seven of every eight start partway through.
  # `registerOffset` is where in the mapping the device starts; a driver ignoring it reads another
  # device's registers.
  registerAddress @3 :UInt64;
  registerOffset @4 :UInt64;
  registerSize @5 :UInt64;

  # The line number of the accompanying interrupt handle. Zero, with no handle, for a device without
  # an interrupt, or whose line another driver holds. The number with no handle means this driver
  # already holds the line through another device it took, and serves both from that handle. See
  # drivers/README.md#wired-lines.
  interruptNumber @6 :UInt32;

  # The device address and size of the accompanying memory, which bind's `device` allocated: what
  # the driver writes into descriptors. It is one run of device addresses below 4 GB, unless the
  # machine has no memory there.
  dmaAddress @7 :UInt64;
  dmaSize @8 :UInt64;

  # All firmware-described windows. The first is the one carried by registerAddress/registerSize;
  # later entries let a bus driver see outbound windows without receiving handles for them.
  registers @9 :List(Region);

  # Active firmware scanout; width zero means absent. Its aperture is registers[0].
  framebuffer @10 :FramebufferLayout;

  # The I/O ports the firmware says this device decodes, on machines with an I/O space.
  #
  # Numbers rather than a handle, since port access is not an object: a driver declaring `io-ports`
  # in its manifest calls ioPortsGrant with these ranges. Empty on aarch64, which has no I/O space,
  # and for devices published by buses whose children decode no ports.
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

# One interrupt line of a device a bus driver found, with the flags of
# common-include/desktop/device_table.h.
struct InterruptLine {
  number @0 :UInt32;
  flags @1 :UInt32;
}

# One device, as reported to programs asking what the machine has.
#
# Unlike Device above, which comes with handles (a register pageset, an interrupt, contiguous
# memory) that confer authority over the device, this carries only the facts, so querying the
# machine does not grant access to it.
struct DeviceSummary {
  # The manager's name for it, which DeviceRegistry.open takes: "block/0", "keyboard/0".
  name @0 :Text;

  # The name's class, and the firmware's name for the device. The class groups devices; the name is
  # for diagnostics. A device that presents several classes is described once under each name.
  class @1 :Text;
  firmwareName @2 :Text;

  # Most specific first, as the firmware listed them.
  identifiers @3 :List(Text);

  # The service name of the driver that serves the name: the one that took the device, or its
  # bus's, for a name the bus published the device with.
  driver @4 :Text;

  # The firmware's first register window and the device's interrupt line. Zero if absent, as for
  # some bus-published devices.
  registerAddress @5 :UInt64;
  registerSize @6 :UInt64;
  interruptNumber @7 :UInt32;
  hasInterrupt @8 :Bool;
}

# A bus driver's channel for reporting devices on its bus.
#
# This is the only interface where a driver informs the manager rather than the reverse. It exists
# because only a bus driver can see its children: nothing outside a PCI bus driver can read
# configuration space, so nothing else can know a function exists, what it is, or where its
# registers were assigned.
#
# Published devices join the table's devices and are matched the same way, against the same
# manifests. A driver cannot tell whether its device came from firmware or a bus.
interface DeviceManager {
  # A register window of this channel's device, beyond the first.
  #
  # bind carries one, since handles are passed positionally against named fields and a list of them
  # cannot be expressed. Devices with several windows use one call per window; every PCI function
  # does, since its first window is configuration space and its base address registers follow.
  #
  # kOutOfBounds for an index the device lacks. The channel identifies the device, so there is no
  # way to ask about another.
  region @1 (index :UInt32) -> (pages :UInt32 $Rpc.handle(pageset), offset :UInt64, size :UInt64);

  # An interrupt line of this channel's device other than its first, which bind carries. Counted from
  # 1, whether or not bind carried one. A line is one process's: kExists while anything holds it, this
  # driver included. kOutOfBounds for an index the device lacks.
  interrupt @4 (index :UInt32) -> (interrupt :UInt32 $Rpc.handle(interrupt));

  publish @0 (parent          :UInt32,
              name            :Text,
              identifiers     :List(Text),
              registers       :List(Region),
              interruptNumber :UInt32,
              interruptFlags  :UInt32,
              # PCI requester, or 0xffffffff when this is not a PCI function.
              messageRequester :UInt32,
              # The function's isolation group, numbered by the bus, or zero for a device that is
              # not a PCI function. Functions sharing a number can reach one another's registers
              # without passing an IOMMU, since nothing between them sends their requests to the
              # root complex; see drivers/pcibus/groups.h.
              isolationGroup  :UInt32,
              # The host bridge's PCI segment and first bus. Zero for devices that are not PCI
              # host bridges and for the ordinary single-segment, bus-zero case.
              pciSegment       :UInt16,
              pciStartBus      :UInt8,
              # The I/O ports this device decodes, for buses whose children have any. PCI publishes
              # none (I/O base address registers cannot be handed to a program), but ACPI namespaces
              # describe them, and some legacy devices are reachable no other way.
              ports           :List(PortRange),
              # The bus-specific channel the class driver will use.
              transport       :UInt32 $Rpc.handle(channel),
              # A device this bus published earlier that this one depends on beyond the bus, or
              # zero: it is offered to drivers once its supplier has been, resumed once its supplier
              # has resumed, and suspended and prepared to stop before it. Another bus's device is
              # refused with kInvalid. PciBus names a GPU for the HD audio function beside it; see
              # drivers/README.md#starting-devices.
              supplier        :UInt64,
              # Classes the bus serves for this device itself, whatever driver binds it, or none:
              # each gets a name of its own ("hid/0"), which programs list and open as they do a
              # bound device's, and opening it reaches the bus's provider, whose connect is told the
              # class and this device's identity. The names last while the device is published and
              # its bus bound. A class the bus's manifest does not present is logged and given no
              # name. The HID transports present `hid` for each function they publish, so programs
              # reach a HID device beside its class driver (drivers/i2c.md#programs).
              presents        :List(Text),
              # The device's lines after `interruptNumber`, in the order `interrupt` counts them.
              moreInterrupts  :List(InterruptLine))
          -> (deviceId :UInt64);

  # Called once by a bus that has published everything, or everything the system could start from: a
  # Mac's PCIe host, whose ports need drivers that are on the system volume, calls it first.
  #
  # A bus answers its bind before enumerating, since the manager is inside that bind and cannot
  # accept a publish until it returns. So a bus's children arrive after the manager has walked past
  # it, and a pass that stopped at the end of its initial list would never offer a disk on a PCI bus
  # to a driver. The pass waits for this instead.
  enumerated @2 () -> ();

  # Withdraws one child previously published through this bus channel. A device ID from another bus
  # is refused even if guessed.
  remove @3 (deviceId :UInt64) -> ();
}

# Whether a suspending device's input should wake the machine; see DeviceProvider.suspend.
enum Wake {
  # The device has no say, which a driver that implements nothing about waking answers.
  indifferent @0;

  # It should: a keyboard, or a bus that armed a link for one.
  wake @1;

  # It must not, even where its bus can only wake for a sibling that should along with it, as a
  # USB device's interfaces share one remote wakeup. A pointer answers this, since a device wakes
  # for any report and moving a mouse should not wake the machine, unless a keyboard's keys move it.
  never @2;
}

# The interface drivers implement to receive devices.
#
# A driver is an ordinary service: the Device Manager opens the name its manifest declares, the
# Loader starts it if needed, and the manager speaks this interface on the returned channel.
interface DriverProvider {
  # Attempts to bind a device. kNotFound declines it and lets the manager try another matching
  # driver. A declining driver must close the transferred handles. The returned channel speaks
  # DeviceProvider and is retained by the manager. Bus drivers receive a `manager` channel granting
  # permission to publish devices.
  #
  # `access` is the kernel's record of the device, through which the driver allocates memory the
  # device reaches, message interrupts and the device's I/O ports (see
  # common-include/base/system/device.h). The `dma` pool is one of its allocations, so closing it
  # releases the pool too.
  #
  # `presents` names the classes, beyond the manifest's `class`, that this device also has, each
  # one from the manifest's `presents`: a display with an accelerator presents `gpu`. The manager
  # gives each a name of its own ("display/0" and "gpu/0") and opens either through the one
  # provider, telling connect which class the caller asked for. A class the manifest does not
  # present is logged and given no name. The names come and go with the device, and the provider
  # alone receives its lifecycle calls.
  #
  # `reset` says the driver reset the device before using it, so nothing a driver bound before it
  # started still runs: the manager then lets go of the memory it kept for drivers of the device
  # that ended (drivers/README.md#when-a-driver-ends). False, the default, keeps that memory, which
  # is right for a driver that takes a device as it finds it.
  #
  # `part` says the device is part of another the driver has, which serves it: a display's second
  # coprocessor, say. It gets no name, so nobody opens it or finds it in a list, and only its
  # lifecycle calls reach the provider. A device that is a part presents nothing.
  #
  # Called once for every device the driver's manifest matches, on the one channel to its one
  # process, so a driver keeps its state per bind. Declining a device because another is bound
  # leaves the second with no driver.
  bind @0 (device     :Device,
           registers  :UInt32 $Rpc.handle(pageset),
           interrupt  :UInt32 $Rpc.handle(interrupt),
           dma        :UInt32 $Rpc.handle(pageset),
           manager    :UInt32 $Rpc.handle(channel),
           transport  :UInt32 $Rpc.handle(channel),
           access     :UInt32 $Rpc.handle(device))
       -> (provider :UInt32 $Rpc.handle(channel), presents :List(Text), reset :Bool,
           part :Bool);
}

# Called by the Device Manager when someone opens one of the driver's devices.
#
# The same shape as the Loader's Provider, for the same reason: channels are point to point, so a
# driver does not listen for callers but is handed the end each caller uses.
interface DeviceProvider {
  # A caller opened one of this device's names. `class` is that name's class, which decides the
  # interface `client` speaks: the manifest's `class`, or one of the classes bind presented. For a
  # bus, `child` is the device the name belongs to when it is one of the names a child was published
  # with (DeviceManager.publish's `presents`), as publish returned it, and zero otherwise.
  # `session`, `application` and `scopes` say who the caller is, as the Loader told the manager
  # (Provider.connect in services/loader/service_registry.capnp): its session, its program's name
  # and the `devices` scopes it declared. A driver that limits what each caller may take, or stops
  # serving one, uses these. They are zero and empty for the manager's own opens.
  #
  # `payer` is the caller's process as the Loader passed it to the manager, by a handle carrying
  # kCharge, kDuplicate and kTransfer: the account a driver charges the memory it allocates for this
  # connection to, as the AMD driver charges a GPU context's system memory. Absent for the
  # manager's own opens and the Loader's. See kernel/memory/memory.md#charging-a-services-clients.
  connect @0 (client :UInt32 $Rpc.handle(channel), class :Text, session :UInt64,
              application :Text, scopes :List(Text), payer :UInt32 $Rpc.handle(process),
              child :UInt64) -> ();

  # The device disappeared. Stop new work, cancel outstanding work, and reply once no operation can
  # still touch it.
  detach @1 () -> ();

  # The machine is about to stop, and everything written has been flushed. Put the device in the
  # state its specification asks for before power is removed, such as an NVMe controller's shutdown
  # notification, and reply once it is there.
  #
  # The device must go on serving callers afterwards: the stop can fail and the machine keep
  # running, and programs are demand-paged from volumes until it stops. A driver that had to leave
  # its device unusable brings it back on the next request. A driver with nothing to do need not
  # implement this; the default kNotFound means exactly that.
  prepareToStop @2 () -> ();

  # For a bus: one of its children has no driver, though every installed driver was offered it. Put
  # it in the lowest power state the bus can bring it back from, if the bus knows that is safe for
  # that kind of device, and reply once it is there. kNotFound leaves it as it is, which is also the
  # default for a bus that does nothing. The manager asks at most once per child.
  idleChild @3 (deviceId :UInt64) -> ();

  # For a bus: bring a child idleChild powered down back to how it was, before the manager offers
  # it to a driver that was installed later, or to its ended driver started again. `reset` says
  # waking reset the child, as leaving D3hot does a PCI function without No_Soft_Reset, which lets
  # the manager release memory as bind's `reset` does.
  wakeChild @4 (deviceId :UInt64) -> (reset :Bool);

  # The machine is about to suspend. To RAM, which `idle` false says, removes the device's power and
  # loses its state. To idle keeps power on, though the device's bus may put it in a low power state
  # that loses its state (see `keepsPower` below), and a driver that cannot bring its device back
  # from RAM may still accept this. Either way,
  # finish or hold the work in progress, stop the device's DMA and interrupts, keep what resume will
  # need, and reply once the device will not touch memory again.
  #
  # Until resume, hold new requests rather than touching the device or failing them. Programs keep
  # running through a suspend, and a request that failed would surface as an error that has nothing
  # to do with the program; one that waits finishes after waking. A disk's held reads include
  # demand paging, so a driver must not need its own disk to answer this or resume.
  #
  # The default, kNotFound, says the driver cannot bring its device back, and the manager refuses
  # the suspend. A driver whose device needs nothing still answers. See services/power.md.
  #
  # `wake` says whether the device's input should wake the machine, and the manager passes that to
  # its bus: `wakers` are the children this device published that answered `wake`, and `quiet`
  # those that answered `never`. A bus arms what it can for its wakers, without waking for a quiet
  # child, and answers `wake` if it armed any, or armed something of its own to wake the machine,
  # as xHCI arms an empty port to wake on a connection, so its own bus arms the next link; it
  # answers `never` if it left a waker unarmed only because of a quiet child sharing its wake.
  # Every child has suspended before its bus is asked. See drivers/README.md#waking-the-machine.
  #
  # `keepsPower` says, of a suspend to idle, that the driver could not bring the device back if it
  # lost its power after all, as one that refuses to suspend to RAM could not. Every other driver's
  # resume copes with that, so a bus may take their power away: `unpowered` are the children this
  # device published that suspended to idle without `keepsPower`, and is empty for RAM, which takes
  # every device's. See drivers/README.md#suspending-to-idle.
  suspend @5 (wakers :List(UInt64), quiet :List(UInt64), idle :Bool, unpowered :List(UInt64))
      -> (wake :Wake, keepsPower :Bool);

  # The machine woke from suspend. Firmware may have reset the device or left it unpowered: bring
  # it back to how suspend left it, from the state it kept, and carry on with what it held. A bus
  # restores what its children need from it first, such as their PCI configuration, since the
  # manager asks a device only once its bus, and its supplier if it has one, have answered, and
  # asks the others meanwhile. Only sent after a successful suspend.
  #
  # A failure is logged and the device left as it is; the other devices are still resumed.
  resume @6 () -> ();
}

# The device directory, which the rest of the system uses.
#
# Reached by opening the service name `devices`, which a program's manifest must declare. Each
# connection is limited by the `devices` scopes its program declared, which the Loader passes with
# it: listing, describing and watching need none, since they report facts rather than grant access,
# while `open`, `rescan`, `prepareToStop` and `suspend` each need the scope named below and fail with
# kAccessDenied without it. See library/loader.md#declared-use.
interface DeviceRegistry {
  # The devices of a class, by name. An empty class names all of them.
  list @0 (class :Text) -> (devices :List(Text));

  # A channel to the named device, speaking its class's interface. kNotFound if no device has the
  # name, and kAccessDenied if the caller did not declare the device's class as a scope, such as
  # `devices:block` for "block/0".
  open @1 (name :Text) -> (device :UInt32 $Rpc.handle(channel));

  # Offers every unbound device to every driver, not only those in the boot archive, and returns the
  # total number of bound devices.
  #
  # The startup pass covers only the archive's drivers, since others cannot start until the system
  # volume is mounted. The Loader calls this once it is, and it first reads the installed volume's
  # driver manifests, so a driver whose program is only on the volume needs no manifest in the
  # archive. It is idempotent: a device already offered to a driver is not offered to it again, so
  # a second call costs only a walk of the list. Needs the scope `rescan`, which the Loader's
  # own connection carries.
  rescan @2 () -> (bound :UInt32);

  # A lossless membership watch. Generation zero returns immediately; otherwise the call waits
  # until membership changes and returns a full snapshot, so a slow watcher cannot miss events.
  watch @3 (class :Text, generation :UInt64) -> (generation :UInt64, devices :List(Text));

  # The devices list() names, with details.
  #
  # A separate method because the two serve different needs: a program looking for something to open
  # wants names only, while a user asking what the machine has wants the rest. An empty class lists
  # all devices.
  describe @4 (class :Text) -> (devices :List(DeviceSummary));

  # Sends DeviceProvider.prepareToStop to every bound device, one at a time, most recently bound
  # first except that a device always goes before its bus and its supplier, and replies once all
  # have answered. `prepared` counts the
  # devices whose drivers did something. The Power service calls this after flushing the volumes.
  #
  # Needs the scope `suspend`. A device prepared by mistake is brought back by its next request.
  prepareToStop @5 () -> (prepared :UInt32);

  # Suspends the machine to RAM, and replies once it has woken.
  #
  # Sends DeviceProvider.suspend to every bound device in the order prepareToStop does; then
  # Acpi.suspend through firmware/0; then DeviceProvider.resume to each device it suspended, each as
  # soon as its bus and its supplier have resumed, alongside the others. The whole of it is here, rather than the Power service
  # calling the firmware itself, because this service is in the boot archive: while the disks are
  # suspended, any program paging code in from a volume waits for them, and the program waking
  # them must not be one of those.
  #
  # A device that refuses (kNotFound) stops the suspend: the devices already suspended are resumed
  # and the call fails with kNoCall, after logging which device refused. With `force`, a device
  # that refuses is left as it is and the machine suspends anyway, for testing the rest on machines
  # with a driver that cannot yet resume; that device may not work afterwards. kNoCall also if
  # there is no firmware device, or it cannot suspend this machine. The Power service calls this
  # after flushing the volumes. Needs the scope `suspend`.
  #
  # Once the machine has woken the call succeeds, even if a device did not come back. `suspended`
  # counts the devices suspended, `refused` those `force` left as they were, and `failed` those of
  # the suspended whose resume failed, each logged by name. A device its bus removed while resuming,
  # as xHCI does with one that is gone or different, was not asked to resume and is not counted.
  suspend @6 (force :Bool) -> (suspended :UInt32, refused :UInt32, failed :UInt32);
}
