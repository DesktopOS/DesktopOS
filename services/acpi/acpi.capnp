@0xc81259eb116f1763;

using Rpc = import "/base/rpc/desktop.capnp";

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
  # Evaluates a namespace object and answers the integer it produced, given an absolute path such
  # as "\\_SB.PCI0._STA".
  #
  # Integers alone. Most of what is worth asking for -- a status, a state, a count -- is one, and a
  # method that answers with a package or a buffer needs a way to say what shape it is that this
  # does not have yet. kInvalid is an object that is not there or produced something else.
  evaluate @0 (path :Text) -> (value :UInt64);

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
}

# What happened. Only the buttons today; a lid, a battery and a thermal trip are the obvious next
# ones and each is a device in the namespace rather than another value here.
enum Event {
  none @0;
  powerButton @1;
  sleepButton @2;
}
