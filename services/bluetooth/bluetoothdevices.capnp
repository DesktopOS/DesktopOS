@0xaefd8355bbaa17a4;

using Bluetooth = import "/bluetooth.capnp";

# The bluetooth service, reached by opening "bluetooth": the devices each controller has paired
# with, kept across boots, and whether Bluetooth is on. It is policy over each controller's
# Bluetooth interface (drivers/bluetooth.capnp), the mechanism. A method naming a controller takes
# the name of its device, such as bluetooth/0, or an empty name for the first. See
# drivers/bluetooth.md#mechanism-in-the-driver-policy-in-a-bluetooth-service.
interface BluetoothDevices {
  # A controller the service found.
  struct Controller {
    name @0 :Text;

    # Its own address, empty until it has come up.
    address @1 :Bluetooth.BluetoothAddress;
    up @2 :Bool;
  }

  # A device paired with, as the system.bluetooth settings keep it, and what its controller says of
  # it now.
  struct Device {
    address @0 :Bluetooth.BluetoothAddress;
    name @1 :Text;

    # The controller it is paired with, by name, or empty when that controller is not here.
    controller @2 :Text;
    connected @3 :Bool;

    # The device its controller published for it, such as its HID device; empty until it connects.
    device @4 :Text;

    # Whether it may connect when it asks to.
    autoConnect @5 :Bool;

    # Its battery's charge in percent, or -1 while it is not connected or does not say.
    battery @6 :Int8 = -1;

    # Whether it is an audio device its controller holds, which `connect` can connect to.
    audio @7 :Bool;
  }

  # Generations start at 1; 0 reads now, and a matching generation waits for a change: a controller
  # found, lost, coming up or going off, a device paired, forgotten, connecting or disconnecting,
  # its battery's charge changing, or Bluetooth turned off or on. One outstanding wait per connection.
  status @0 (since :UInt64) -> (generation :UInt64, controllers :List(Controller),
                                devices :List(Device), off :Bool);

  # Scans with the controller for `milliseconds`, at most a minute, and lists the peers heard.
  # kNotFound when there is no such controller; kNotReady while it is not up, or Bluetooth is off.
  scan @1 (controller :Text, milliseconds :UInt32) -> (peers :List(Bluetooth.BluetoothPeer));

  # Pairs with a peer a scan heard, as Bluetooth.pair does, and keeps the bond: its keys in the key
  # agent and the device in the settings. Replies once the bond is kept. kNotFound when there is no
  # such controller, and otherwise Bluetooth.pair's errors.
  pair @2 (controller :Text, address :Bluetooth.BluetoothAddress) -> ();

  # Forgets a device paired with: has its controller forget it, if the controller is here, and
  # drops its keys and its entry in the settings. kNotFound when no device has that address.
  forget @3 (address :Bluetooth.BluetoothAddress) -> ();

  # Turns Bluetooth off, which turns every controller off and so disconnects every device, or back
  # on, when each controller comes up and is given its bonds again. Kept in the system.bluetooth
  # settings, so it lasts across restarts.
  setOff @4 (off :Bool) -> ();

  # Connects to an audio device paired with, or disconnects it and keeps it paired, as
  # Bluetooth.connect and disconnect do. kNotFound when no controller that is up holds it, and
  # otherwise their errors.
  connect @5 (address :Bluetooth.BluetoothAddress) -> ();
  disconnect @6 (address :Bluetooth.BluetoothAddress) -> ();
}
