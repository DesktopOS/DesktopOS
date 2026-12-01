@0xd46e42ab004e8e80;

# What the bluetooth service tells a program of phones nearby offering their passkeys: the
# advertisements a phone broadcasts for FIDO's hybrid transport, as one does once it has scanned the
# QR code a browser shows to sign in with a passkey the phone keeps, so the browser knows the phone
# is near. It is reached by opening "bluetooth.passkeys", which every bundle may use
# (library/loader.md#what-a-bundle-may-use): it hears nothing but these advertisements, whose data
# only the program that made the QR code can read, and it cannot pair, connect, or turn Bluetooth
# on. See drivers/bluetooth.md#passkeys-from-a-phone.
interface BluetoothPasskeys {
  # One advertisement's service data, as a phone last broadcast it.
  struct Advertisement {
    # The 16-bit service UUID it was advertised for: 0xfff9, FIDO's, or 0xfde2, Google's, which
    # some phones use.
    uuid @0 :UInt16;

    # The data after the UUID: for the hybrid transport, 20 bytes encrypted with a key the QR code
    # carries.
    data @1 :Data;

    # The signal strength of the advertisement that last carried it, in dBm.
    rssi @2 :Int8;
  }

  # Whether a Bluetooth controller is here, and whether Bluetooth is on with one of them up.
  # Generations start at 1; 0 reads now, and a matching generation waits for a change, which may
  # leave both as they were.
  state @0 (since :UInt64) -> (generation :UInt64, present :Bool, on :Bool);

  # The advertisements heard by the first controller that is up, which scans for them while a call
  # waits and for five seconds after each replies, so a caller asking again keeps it scanning; each
  # phone's latest, the most recently changed last. What the scan heard is forgotten when it ends.
  # The generation counts advertisements heard whose data is new; 0 reads now, which starts the
  # scan, and a matching generation waits for a new one or for `milliseconds`, at most a minute,
  # then replies with what the scan holds. kNotReady while Bluetooth is off or no controller is up.
  advertisements @1 (since :UInt64, milliseconds :UInt32)
      -> (generation :UInt64, advertisements :List(Advertisement));
}
