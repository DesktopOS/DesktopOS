@0xc81259eb116f1763;

using Rpc = import "/base/rpc/desktop.capnp";
using Power = import "/power.capnp";

# What the firmware can be asked to do, and what it says about itself.
#
# Reached the way any bound device is: the ACPI service registers under the class `firmware`, so a
# caller opens `firmware/0` through the DeviceRegistry rather than opening the service by name --
# that name is the Device Manager's, and what it answers there is DriverProvider.
#
# Every call here runs the interpreter, which means running AML the firmware wrote. It is done on a
# thread of the service's own and not on the executor: a control method may sleep, may wait on an
# Embedded Controller, and is in any case not something to hold an RPC loop for. See
# services/acpi/acpi.md.
interface Acpi {
  # Evaluates a namespace object and answers what it produced, given an absolute path such as
  # "\\_SB.PCI0._CRS". kInvalid is an object that is not there, or one that would not fit.
  #
  # A diagnostic, and meant to read as one. It hands back what the firmware said in the shape the
  # firmware said it, so a caller has to know that the third element of _BST is the remaining
  # capacity -- and a caller that knows that is a caller this service should have spared the
  # trouble. What a device class is worth asking for belongs in a method of its own here, where the
  # decoding is written once. This is for looking, and for the things nothing has a method for yet.
  evaluate @0 (path :Text) -> (result :Value);

  # Turns the machine off, by way of \_S5. Does not answer: the caller is gone before a reply could
  # be written.
  #
  # This is the only way to turn the machine off. The kernel cannot: S5 needs \_S5_ out of the DSDT,
  # which means the interpreter, which is here. What the kernel keeps is a reset.
  powerOff @1 () -> () $Rpc.oneWay;

  # Restarts the machine through the FADT's reset register. Does not answer, for the same reason.
  reset @2 () -> () $Rpc.oneWay;

  # The next event after `seen`, which is how many the caller has already been told about.
  #
  # Lossless in the sense that matters: the count says how many have happened, so a caller that was
  # slow learns it missed some rather than being told nothing. It does not queue them -- what is
  # reported is the most recent, and a caller wanting every press of a button is a caller wanting
  # something a button cannot promise.
  #
  # The call does not answer until there has been one, so a caller asks again as soon as it is told.
  watch @3 (seen :UInt64) -> (count :UInt64, event :Event);

  # Every control-method battery the namespace holds, decoded.
  #
  # This is what the note on `evaluate` means by a device class having a method of its own: the
  # third element of `_BST` is the remaining capacity, and `_BIF` and `_BIX` are the same list with
  # different lengths. Deciding that once here is worth more than every caller deciding it again.
  #
  # An empty list is a machine with no battery, which is the answer and not a failure -- a desktop
  # has none, and a caller that asked has to draw nothing. Both the machines this builds for are
  # such a machine; see services/acpi/acpi.md.
  batteries @4 () -> (batteries :List(Power.Battery));

  # Whether the machine is on mains power, from the AC adapter's `_PSR`.
  #
  # `present` is false on a machine with no `ACPI0003` device at all, and `online` means nothing
  # there: a machine that cannot say whether it is plugged in is not a machine that is unplugged.
  acAdapter @5 () -> (present :Bool, online :Bool);
}

# One value out of the namespace: an integer, a string, a buffer, or a package of those. What AML
# can produce and this cannot is a reference to another object, a processor, a power resource and
# the other kinds that name something rather than hold it; each of those comes back as `other`
# carrying the ACPI type number, so one odd element does not cost the package it is in.
#
# Packages nest, so this does. Both the nesting and the sizes are bounded by the service -- the
# lengths are the firmware's to choose and a message has to fit in a channel.
struct Value {
  union {
    integer @0 :UInt64;
    string @1 :Text;
    buffer @2 :Data;
    package @3 :List(Value);
    other @4 :UInt32;
  }
}

# What happened. The buttons and the batteries today; a lid and a thermal trip are the obvious next
# ones and each is a device in the namespace rather than another value here.
enum Event {
  none @0;
  powerButton @1;
  sleepButton @2;

  # A battery or the AC adapter says something about it has changed. Which one is not carried: what
  # a caller does about it is read them all again, and a second event while it was reading would
  # make a name stale before it arrived.
  batteryChanged @3;
}
