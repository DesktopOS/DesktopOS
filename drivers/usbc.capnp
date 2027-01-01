@0xc5a1e0d84b7f2936;

# What is in a USB-C port, as the chip that runs the port has settled it with the other end.
struct UsbcState {
  plugged @0 :Bool;

  # The plug is in the other way up, so the lanes have to be swapped.
  flipped @1 :Bool;

  # What the connection carries. Any of these may go without the others: a charger has none.
  usb2 @2 :Bool;
  usb3 @3 :Bool;
  displayPort @4 :Bool;
  thunderbolt @5 :Bool;

  # This machine is the USB host, rather than the device.
  host @6 :Bool;
}

# A USB-C port, which is the `usbc` class. See drivers/README.md#a-macs-usb-c-ports.
interface UsbcPort {
  # A lossless watch. Generation zero returns immediately; otherwise the call waits until the state
  # is another than it was at `generation`. A plug coming out is told at once, and anything else
  # once it has held for half a second, since the two ends settle one thing after another.
  watch @0 (generation :UInt64) -> (generation :UInt64, state :UsbcState);
}
