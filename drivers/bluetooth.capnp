@0xf912c673b765f566;

using Rpc = import "/base/rpc/desktop.capnp";

# One Bluetooth controller, as the Bluetooth driver publishes it under the class `bluetooth`. The
# driver keeps nothing across boots, nor across turning the controller off: what to remember is the
# bluetooth service's, which takes each bond from `bonds` and hands it back with `restore`. See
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

# A peer a scan heard: advertising over LE, or answering an inquiry over Classic.
struct BluetoothPeer {
  address @0 :BluetoothAddress;

  # Empty if it has not said.
  name @1 :Text;

  # The signal strength it was last heard at, in dBm.
  rssi @2 :Int8;

  # Its GAP appearance, such as 0x03c2 for a mouse, or zero if it has not said.
  appearance @3 :UInt16;

  connectable @4 :Bool;

  # The services its advertisement lists that have 16-bit UUIDs, such as 0x1812 for HID.
  services @5 :List(UInt16);

  # The class of device a Classic peer gave, such as 0x240418 for headphones, or zero for a peer
  # heard over LE alone.
  deviceClass @6 :UInt32;
}

# Service data an LE peer advertised for a 16-bit service UUID, as `serviceData` hears it.
struct BluetoothServiceData {
  address @0 :BluetoothAddress;
  uuid @1 :UInt16;

  # The data after the UUID, as the peer last advertised it.
  data @2 :Data;

  # The signal strength of the advertisement that last carried it, in dBm.
  rssi @3 :Int8;
}

# A key a bond holds, and how the pairing that made it protected it.
struct BluetoothKey {
  # 16 bytes, least significant first, as the security manager carries them.
  value @0 :Data;

  # Whether the pairing protected against impersonation, which Just Works does not.
  authenticated @1 :Bool;
  secureConnections @2 :Bool;

  # The encryption key's size the pairing agreed, in bytes, from 7 to 16.
  size @3 :UInt8;

  # A long-term key's EDIV and Rand, which name it when the peer asks for encryption; zero for one
  # LE Secure Connections made.
  ediv @4 :UInt16;
  rand @5 :UInt64;
}

# What a controller keeps of a peer it has bonded with, which connects and encrypts without pairing
# again. An LE peer's bond holds a long-term key or a signature key, or both, and a Classic peer's a
# link key.
struct BluetoothBond {
  # The peer's identity address.
  address @0 :BluetoothAddress;
  name @1 :Text;

  # The long-term keys: the peer's, which encrypts when this controller connects, and this
  # controller's, which encrypts when the peer connects. LE Secure Connections makes one key,
  # given as both.
  peerLongTermKey @2 :BluetoothKey;
  localLongTermKey @3 :BluetoothKey;

  # The key that resolves the peer's private addresses to `address`.
  identityResolvingKey @4 :BluetoothKey;

  # The key that signs the peer's unencrypted writes.
  signatureKey @5 :BluetoothKey;

  # A Classic peer's link key, whose EDIV and Rand are zero, and its class of device, or zero if it
  # has not said.
  linkKey @6 :BluetoothKey;
  deviceClass @7 :UInt32;
}

# A peer the driver has paired with or been given the bond of, and serves.
struct BluetoothDevice {
  address @0 :BluetoothAddress;
  name @1 :Text;
  connected @2 :Bool;
  bonded @3 :Bool;

  # The device published for it: its HID device, which its class driver binds, or an audio device's
  # `audio-output`. Empty until published, which for a restored bond is at once for an audio device
  # and once it first connects for any other.
  device @4 :Text;

  # Input reports received from it since the driver started.
  reports @5 :UInt64;

  # Its battery's charge in percent, from its Battery service, or -1 while it is disconnected or
  # has no Battery service.
  battery @6 :Int8 = -1;

  # Whether it is an audio device, which `connect` can connect to.
  audio @7 :Bool;
}

# A pairing `pair` is making that waits for the person: a passkey they type on the peer, as a
# keyboard takes one, or compare with the one the peer shows.
struct BluetoothPrompt {
  # The peer, by the address `pair` was given.
  address @0 :BluetoothAddress;

  # Empty if it has not said.
  name @1 :Text;

  # Six digits, from 0 to 999999.
  passkey @2 :UInt32;

  # Whether the peer shows the passkey too, so the person says whether the two match, through
  # `answer`. Otherwise they type it on the peer, which then answers for itself.
  compare @3 :Bool;
}

# What a button of an audio device's asks for.
enum BluetoothButton {
  play @0;
  pause @1;
  stop @2;
  next @3;
  previous @4;
  # From a device that leaves its volume to the computer.
  volumeUp @5;
  volumeDown @6;
}

interface Bluetooth {
  # The controller's own address and Bluetooth version (the HCI version number: 10 is 5.1), and
  # which transports it supports. Waits while the controller is coming up or being turned on or
  # off; kNotReady while it is off, or when it did not come up.
  describe @0 () -> (address :BluetoothAddress, version :UInt8, lowEnergy :Bool, classic :Bool);

  # Scans actively for LE peers, and inquires for Classic ones, for `milliseconds`, then returns
  # every peer heard meanwhile.
  scan @1 (milliseconds :UInt32) -> (peers :List(BluetoothPeer));

  # Connects to a peer a scan heard, pairs with it and bonds, and publishes its HID device; replies
  # once the device is published. A peer with no keys or display pairs as Just Works; one with keys
  # or a display, by a passkey the person types on it or compares, which `prompts` gives and
  # `answer` answers. A peer advertising itself as a keyboard must pair by a passkey. Only a pairing
  # asked for here is accepted, so a peer cannot pair by approaching. A Classic peer whose class of
  # device says audio, such as headphones, pairs over Classic, must offer an A2DP sink, and connects
  # again when it asks to, published as an audio device. kNotFound for an address no scan heard,
  # kTimedOut if it does not connect, kCanceled if the person refused the pairing through `answer`,
  # kAccessDenied if pairing fails otherwise, as when the passkey typed was wrong, and kBadFormat
  # for a peer with no HID service this reads, or no A2DP sink; a bond the failed pairing made is
  # dropped. A bonded peer is connected again whenever it advertises to this controller. See
  # drivers/bluetooth.md#pairing.
  pair @2 (address :BluetoothAddress) -> ();

  # The peers paired with or restored since the controller was last turned on. Generations start at
  # 1, and count changes to the controller's peers: a bond made, changed, restored or forgotten,
  # a peer connecting or disconnecting, a device published, and a battery's charge changing. 0 reads now, and a matching
  # generation waits for the next change.
  devices @3 (since :UInt64) -> (generation :UInt64, devices :List(BluetoothDevice));

  # Every bond the controller holds, those made by pairing and those restored, with the generation
  # `devices` counts, and waiting as it does; a bond a pairing is making appears once `pair`
  # answers. Turning the controller off loses its bonds, which a caller keeping them keeps.
  bonds @4 (since :UInt64) -> (generation :UInt64, bonds :List(BluetoothBond)) $Rpc.secret;

  # Hands bonds back, as made before the controller was last turned on: each peer is connected again
  # when it advertises to the controller, and its device published when it first connects. A bond
  # for a peer the controller already holds is left alone. Waits for the controller to come up.
  # kInvalid for a bond with no long-term, signature or link key, an address that cannot be a
  # peer's, or a key that is not 16 bytes, when nothing is restored; kNotReady while off.
  restore @5 (bonds :List(BluetoothBond)) -> () $Rpc.secret;

  # Forgets a peer: disconnects it, withdraws its device and drops its bond. kNotFound if the
  # controller holds nothing for that address.
  forget @6 (address :BluetoothAddress) -> ();

  # Turns the controller off, which resets it, disconnects every peer and withdraws their devices,
  # and forgets everything the driver held for it; or on, which brings it up afresh and replies
  # once it is up. Waits for a pairing in progress. Unlike suspend, which keeps the controller's
  # state, nothing survives off; a caller restores the bonds it keeps.
  setPowered @7 (on :Bool) -> ();

  # When the controller's USB side may be suspended (drivers/README.md#selective-suspend), until the
  # driver ends, across turning the controller off and on. A serial controller has no such suspend,
  # and accepts this to no effect.
  setSuspend @8 (when :Suspend) -> ();

  # The pairings `pair` is making that wait for the person, each until the peer took the passkey,
  # the person answered a comparison, or the pairing ended. Generations start at 1 and count
  # prompts appearing and going; 0 reads now, and a matching generation waits for the next change.
  prompts @9 (since :UInt64) -> (generation :UInt64, prompts :List(BluetoothPrompt)) $Rpc.secret;

  # Answers the prompt of the peer `pair` was given `address` for: whether the passkeys of a
  # comparison match, or, with false, that the person refused the pairing, which then fails.
  # kNotFound when no prompt waits for that address.
  answer @10 (address :BluetoothAddress, accept :Bool) -> ();

  # The service data LE peers advertise for the 16-bit service UUIDs `uuids`, from one to eight,
  # heard by an active scan that runs while a call waits and for five seconds after each replies,
  # so a caller asking again keeps it running: each peer's latest data for each UUID asked for
  # during the scan, the most recently changed last, up to 32. What the scan heard is forgotten
  # when it ends, as it does when the controller is turned off. The generation counts data heard
  # that differs from what that peer last advertised for that UUID, and goes on from one scan to
  # the next. 0 reads now, which starts the scan, and a matching generation waits for new data or
  # for `milliseconds`, at most a minute, then replies with what the scan holds. kInvalid for no
  # UUIDs or more than eight, kNotReady while the controller is off. See
  # drivers/bluetooth.md#service-data.
  serviceData @11 (uuids :List(UInt16), since :UInt64, milliseconds :UInt32)
      -> (generation :UInt64, heard :List(BluetoothServiceData));

  # Connects to an audio device the controller holds the bond of, for one that does not connect by
  # itself, as headphones a phone used last do not. Replies once it is connected, at once if it was.
  # kNotFound for an address that is not such a device's, kTimedOut if it does not answer or would
  # not encrypt, and kNotReady while the controller is off.
  connect @12 (address :BluetoothAddress) -> ();

  # Disconnects an audio device and keeps its bond, so it may connect again. kNotFound and kNotReady
  # as for `connect`.
  disconnect @13 (address :BluetoothAddress) -> ();

  # The buttons pressed on connected audio devices since `since`, in order, at most the last 16.
  # Generations start at 1 and count presses; 0 reads now and gives none, and a matching generation
  # waits for a press.
  buttons @14 (since :UInt64) -> (generation :UInt64, buttons :List(BluetoothButton));

  # Tells every audio device whether something plays, now and as each connects, by which some choose
  # whether their button says play or pause.
  setPlaying @15 (playing :Bool) -> ();

  enum Suspend {
    # While the controller has no connection and nothing has crossed the bus for two seconds, as
    # Linux's btusb allows: a connected peer's first packet after a pause never waits for a resume.
    # The default.
    whenDisconnected @0;

    # Whenever nothing has crossed the bus for two seconds, connected or not. That saves power while
    # a connected mouse is still, and costs a resume before its first report, which on the laptop
    # takes 61 to 64 ms.
    whenIdle @1;
  }
}
