@0xc81259eb116f1763;

using Rpc = import "/base/rpc/desktop.capnp";
using Power = import "/power.capnp";
using Gpio = import "/gpio.capnp";

# Firmware operations and information.
#
# Reached like any bound device: the ACPI service registers under the class `firmware`, so callers
# open `firmware/0` through the DeviceRegistry rather than opening the service by name, which
# belongs to the Device Manager, where it implements DriverProvider. A Mac has no ACPI, and its SMC's
# driver has the class there, implementing what it can (drivers/README.md#a-macs-smc).
#
# Every call runs the interpreter, which executes firmware-written AML. That happens on a service
# thread, not the executor, since a control method may sleep or wait on an Embedded Controller. See
# services/acpi/acpi.md.
interface Acpi {
  # Evaluates a namespace object by absolute path, such as "\\_SB.PCI0._CRS", and returns the
  # result. kInvalid for an absent object or a result too large to return.
  #
  # A diagnostic tool. It returns the firmware's raw result, so a caller must know, for example,
  # that _BST's third element is the remaining capacity. Device classes worth querying get their own
  # methods here, with the decoding written once; this is for inspection and for what has no method
  # yet.
  evaluate @0 (path :Text) -> (result :Value);

  # Turns the machine off through \_S5. Replies only if the machine is still on, with an error.
  #
  # This is the only way to power off: S5 requires \_S5_ from the DSDT, which needs the interpreter,
  # so the kernel cannot. The kernel keeps only reset.
  powerOff @1 () -> ();

  # Restarts the machine through the FADT's reset register. Replies as powerOff does.
  reset @2 () -> ();

  # The next event after `seen`, the count the caller has already been told.
  #
  # Nothing is lost silently: the count says how many events happened, so a slow caller learns it
  # missed some. Events are not queued; only the most recent is reported, since a caller cannot rely
  # on receiving every button press anyway.
  #
  # The call waits until an event occurs, so callers ask again as soon as it returns.
  watch @3 (seen :UInt64) -> (count :UInt64, event :Event);

  # Every control-method battery in the namespace, decoded.
  #
  # The device-class method the note on `evaluate` describes: `_BST`'s third element is the
  # remaining capacity, and `_BIF` and `_BIX` are the same list with different lengths. Decoding
  # once here saves every caller from doing it.
  #
  # An empty list means no battery, which is a valid answer: a desktop has none, and callers draw
  # nothing.
  batteries @4 () -> (batteries :List(Power.Battery));

  # Whether the machine is on mains power, from the AC adapter's `_PSR`.
  #
  # `present` is false with no `ACPI0003` device, and then `online` means nothing: a machine that
  # cannot report whether it is plugged in is not necessarily unplugged.
  acAdapter @5 () -> (present :Bool, online :Bool);

  # The devices whose I2cSerialBus connection names the controller at `controller`, the absolute
  # path a bound device's name gives, such as "\\_SB_.I2CA".
  #
  # The service does not publish these itself: a device on an I2C bus has no registers, only an
  # address, and its driver needs a transport only the controller's driver can provide. So that
  # driver asks here and publishes them. See drivers/i2c.md. An empty list is a valid answer.
  i2cDevices @6 (controller :Text) -> (devices :List(AcpiI2cDevice));

  # Evaluates the _DSM (device-specific method) of the device at `device` with the given UUID,
  # revision and function, and no further arguments, returning its result.
  #
  # `uuid` is the textual form, "3cdff6f7-4267-4555-ad05-b30a3d8938de", converted to the byte order
  # AML's ToUUID produces. kInvalid for a malformed UUID, an absent method, or a method that returns
  # nothing.
  deviceSpecific @7 (device :Text, uuid :Text, revision :UInt64, function :UInt64)
      -> (result :Value);

  # The first PNP0C0D lid's _LID: zero means closed, nonzero open. `present` is false with no lid
  # or an unreadable state; then `open` means nothing and callers retain their previous state.
  # Read at startup and after every watch reply, since events coalesce and a lidChanged can be
  # replaced by a different event before the caller asks again.
  #
  # `wakes` counts the suspends the machine has woken from since the service started, as of the
  # reading, so a caller can tell a reading taken after a wake from one taken before the sleep even
  # when its request was sent before the machine slept.
  lid @8 () -> (present :Bool, open :Bool, wakes :UInt64);

  # Whether there is a wireless button, and how many presses it has reported since the service
  # started. A caller acts on the change in `presses` after each watch reply, since watch reports
  # only the latest event and a press can be replaced by another before the caller asks again.
  wirelessButton @9 () -> (present :Bool, presses :UInt64);

  # Suspends the machine to RAM (S3) and replies once it has woken, or failed to sleep.
  #
  # Suspends the machine as `sleepState` says, and returns once it is awake again. To RAM: runs _PTS,
  # arms the lid, any button devices and the PCI functions in `wakers` to wake the machine, and has
  # the kernel make the final register write, since the processors' state must be saved first; then
  # _WAK. To idle: arms the same, tells the LPS0 device, and has the kernel stop the processors
  # until an interrupt from the firmware or a device on one of `wakeLines`, the wired lines of the
  # devices that asked to wake the machine; the firmware's events that ask for nothing more put it
  # back to sleep. Watchers are told `resumed` afterwards. Devices are not prepared here: the Device
  # Manager suspends them around this call, and their buses have armed `wakers` to signal a wake
  # (PME) by then. See services/power.md and services/acpi/acpi.md#suspending.
  #
  # kNoCall if the machine cannot sleep, or the kernel has no way to enter the state. Otherwise the
  # kernel's error if the machine did not sleep. A waker the namespace gives no wake event is
  # logged and does not stop the suspend.
  suspend @10 (wakers :List(PciAddress), wakeLines :List(UInt32)) -> ();

  # The firmware's `instance`th table (from 1) with the four-character `signature`, such as "VFCT",
  # whole and with its header, in a pageset `size` bytes long, since a table can be larger than a
  # message. A GPU driver finds its video BIOS this way. kNotFound if there is no such table.
  table @11 (signature :Text, instance :UInt32)
      -> (pages :UInt32 $Rpc.handle(pageset), size :UInt64);

  # A PCI function as the namespace describes it: `path`, its own device, found by _ADR under the
  # bridges above it, or empty where firmware does not describe it; and where its interrupt pin is
  # routed. `pin` is the function's Interrupt Pin register, 1 for INTA to 4 for INTD, or zero to
  # route nothing. The nearest bridge whose _PRT has an entry for the pin decides, the pin swizzled
  # through each bridge without one as a PCI-to-PCI bridge routes it; an entry names a global system
  # interrupt, level-triggered and active low, or a PCI interrupt link device, whose current setting
  # is taken as it stands. `routed` is false where nothing routes the pin, or the link has no
  # interrupt set. `link` names the link device the route went through, if any. See
  # services/acpi/acpi.md#pci-functions.
  pciFunction @12 (function :PciAddress, pin :UInt8)
      -> (path :Text, routed :Bool, interrupt :UInt32, level :Bool, activeLow :Bool, link :Text);

  # A UEFI variable as the machine started: its value, and its attributes as GetVariable gives them.
  # `vendor` is the vendor GUID in its textual form, such as
  # "92daaf2f-c02b-455b-b2ec-f5a3594f4aea". Only the variables of the vendors the loader passes on
  # can be read, as the loader read them; see services/acpi/acpi.md#firmware-variables. kNotFound
  # for any other, and on a machine that did not start through the loader. kInvalid if `vendor` is
  # not a GUID.
  variable @13 (name :Text, vendor :Text) -> (value :Data, attributes :UInt32);

  # How the machine sleeps: `offered` if it can, and `idle` if by suspending to idle rather than to
  # RAM (S3). Idle where the FADT sets the Low Power S0 Idle flag, or `sleep=idle` is on the boot
  # command line; otherwise RAM, where the firmware has \_S3_. The Device Manager asks before
  # suspending any device, so their drivers know which. See services/acpi/acpi.md#suspending.
  sleepState @14 () -> (offered :Bool, idle :Bool);
}

# The channel the ACPI service publishes a PCI host bridge with, for the bus driver that binds it:
# what the namespace says about the functions behind that bridge, as Acpi.pciFunction answers it,
# within the bridge's own segment. PciBus asks here rather than through firmware/0, which a driver
# in the boot archive cannot open before the system volume it is enumerating the disks of is
# mounted. See services/acpi/acpi.md#pci-functions.
interface PciHostBridge {
  function @0 (requester :UInt16, pin :UInt8)
      -> (path :Text, routed :Bool, interrupt :UInt32, level :Bool, activeLow :Bool, link :Text);
}

# A PCI function, by its host bridge's segment and its requester ID: bus in bits 8-15, device in
# 3-7 and function in 0-2.
struct PciAddress {
  segment @0 :UInt16;
  requester @1 :UInt16;
}

# One device on an I2C bus, from its _CRS.
struct AcpiI2cDevice {
  # The device's absolute namespace path, which also names it to the Device Manager.
  name @0 :Text;

  # "acpi:" and its _HID, then each _CID, as for published devices.
  identifiers @1 :List(Text);

  # Its address on the bus, and whether that address is ten bits rather than seven.
  address @2 :UInt16;
  tenBitAddress @3 :Bool;

  # The fastest clock the device accepts, in hertz.
  speed @4 :UInt32;

  # The device's interrupt, when it has one through a GPIO controller.
  interrupt @5 :Gpio.GpioInterrupt;
}

# One namespace value: an integer, a string, a buffer, or a package of those. Other AML object kinds
# (references, processors, power resources and others that name something rather than hold a value)
# are returned as `other` with the ACPI type number, so one unusual element does not fail its
# package.
#
# Packages nest, so this does. The service bounds nesting and sizes, since the firmware chooses
# lengths and a message must fit in a channel.
struct Value {
  union {
    integer @0 :UInt64;
    string @1 :Text;
    buffer @2 :Data;
    package @3 :List(Value);
    other @4 :UInt32;
  }
}

# Firmware notifications. State changes tell callers to reread the device-class methods above.
enum Event {
  none @0;
  powerButton @1;
  sleepButton @2;

  # A battery or the AC adapter changed. Which one is not included: callers reread all of them, and
  # a further event during the read would make a name stale anyway.
  batteryChanged @3;

  # A brightness key, reported by firmware as a notification on a display output that has _BCM
  # (0x86 up, 0x87 down), as the ACPI video extension defines. The compositor acts on these.
  brightnessUp @4;
  brightnessDown @5;

  # A lid received notification 0x80. Its current state is returned by lid.
  lidChanged @6;

  # The key that turns the radios off and on, reported by firmware as notification 0x80 on a
  # wireless button device such as HP's HPQ6001. The firmware changes nothing itself; the wireless
  # service acts on the count wirelessButton returns.
  wirelessButton @7;

  # The machine woke from suspend. Anything could have changed while it slept, and the firmware
  # sends no notification for it, so callers reread every state they follow: the lid, the
  # batteries and the AC adapter.
  resumed @8;

  # The key that mutes the microphone, where firmware reports it as an event of its own, as Dell's
  # does. The compositor acts on it.
  microphoneMute @9;
}
