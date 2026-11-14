@0xf912c673b765f566;

# One Bluetooth controller, as the Bluetooth driver publishes it under the class `bluetooth`. The
# driver keeps nothing across boots; what to remember is the bluetooth service's. See
# drivers/bluetooth.md.

enum BluetoothAddressType {
  public @0;
  random @1;
}

struct BluetoothAddress {
  # Six bytes, most significant first, as addresses are written.
  bytes @0 :Data;
  type @1 :BluetoothAddressType;
}

# A peer heard advertising.
struct BluetoothPeer {
  address @0 :BluetoothAddress;

  # Empty if it has not said.
  name @1 :Text;

  # The signal strength of its last advertisement, in dBm.
  rssi @2 :Int8;

  # Its GAP appearance, such as 0x03c2 for a mouse, or zero if it has not said.
  appearance @3 :UInt16;

  connectable @4 :Bool;
}

interface Bluetooth {
  # The controller's own address and Bluetooth version (the HCI version number: 10 is 5.1), and
  # which transports it supports. kNotReady until the controller has been brought up.
  describe @0 () -> (address :BluetoothAddress, version :UInt8, lowEnergy :Bool, classic :Bool);

  # Scans actively for LE peers for `milliseconds`, then returns every peer heard meanwhile.
  scan @1 (milliseconds :UInt32) -> (peers :List(BluetoothPeer));
}
