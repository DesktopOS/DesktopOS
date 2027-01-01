@0xa405775c1b351950;

using Rpc = import "/base/rpc/desktop.capnp";

# PciBus's channel for one of its functions, which the Device Manager gives the function's driver as
# bind's `transport`. Only PciBus can reach configuration space past what a driver maps, so a
# function's power state is changed here. See drivers/README.md#sleeping-while-idle.
interface PciFunction {
  # Saves the function's header, enables its PME, moves it to D3hot and replies once it is back in
  # D0, with its PME disabled and, if leaving D3hot reset it, its header restored: either because it
  # signaled a PME (`signaled`), which PciBus notices from its PME_Status within a second, or
  # because `wake` was called. `reset` says returning reset the function, as leaving D3hot does one
  # without No_Soft_Reset, so its driver sets it up as at bind.
  #
  # The driver stops the device first and arms what should wake it; nothing may touch its registers
  # until the reply. kNoCall for a function that cannot signal a PME from D3hot; kNotReady while it
  # sleeps already.
  sleep @0 () -> (signaled :Bool, reset :Bool);

  # Ends a sleep, and replies once the function is back in D0 and the sleep has replied. Nothing
  # happens for a function that is not asleep.
  wake @1 () -> ();

  # A channel to the function's node in the devicetree (services/devicetree/devicetree.capnp), which
  # holds what the function cannot say itself, such as a network card's address. kNotFound where the
  # devicetree has none for it.
  node @2 () -> (node :UInt32 $Rpc.handle(channel) $Rpc.speaks("DevicetreeNode"));

  # Resets the function alone (PCI Express's function level reset), and replies once it answers
  # again, with its header and the controls of its PCI Express capability as they were. The driver
  # programs its message interrupts again, and everything else of the function's own. kNoCall for
  # a function that has no such reset; kNotReady for one that is asleep.
  reset @3 () -> ();
}
