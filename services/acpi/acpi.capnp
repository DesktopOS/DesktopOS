@0xc81259eb116f1763;

using Rpc = import "/base/rpc/desktop.capnp";
using Power = import "/power.capnp";

# Firmware operations and information.
#
# Reached like any bound device: the ACPI service registers under the class `firmware`, so callers
# open `firmware/0` through the DeviceRegistry rather than opening the service by name, which
# belongs to the Device Manager, where it implements DriverProvider.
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

  # Turns the machine off through \_S5. Never replies, since the caller is gone before a reply could
  # be written.
  #
  # This is the only way to power off: S5 requires \_S5_ from the DSDT, which needs the interpreter,
  # so the kernel cannot. The kernel keeps only reset.
  powerOff @1 () -> () $Rpc.oneWay;

  # Restarts the machine through the FADT's reset register. Never replies, for the same reason.
  reset @2 () -> () $Rpc.oneWay;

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

# Event kinds: buttons, batteries and brightness keys so far. A lid or thermal trip would each be a
# namespace device rather than another value here.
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
}
