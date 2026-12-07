@0x86b2e7a7cb7dc90d;

using Rpc = import "/base/rpc/desktop.capnp";
using Wireless = import "/wireless.capnp".Wireless;

# The wireless service, reached by opening "wireless": the networks the system knows, and which one
# each radio joins. It is policy over each radio's Wireless interface (drivers/wireless.capnp), the
# mechanism. A method naming a radio takes the name of its ethernet device, or an empty name for the
# first radio the service manages. See drivers/wireless.md, The wireless service.
interface WirelessNetworks {
  # A network the service joins when a radio hears it. Its key stays in the settings.
  struct Known {
    ssid @0 :Data;
    security @1 :Wireless.Security;
    # Joined by probing for its name, since its access points leave it out of their beacons.
    hidden @2 :Bool;
    # Whether the service joins it without being asked.
    autoJoin @3 :Bool;
  }

  # One radio, and what it is joined to or joining, as its Wireless.status reports.
  struct Radio {
    name @0 :Text;
    address @1 :Data;
    # False while the system.wireless settings leave the radio to other programs, when the rest
    # describes nothing.
    managed @2 :Bool;
    # Set by leave, until the next join: the radio joins nothing on its own.
    paused @3 :Bool;
    state @4 :Wireless.State;
    ssid @5 :Data;
    bssid @6 :Data;
    channel @7 :Wireless.Channel;
    signal @8 :Int16;
    bitsPerSecond @9 :UInt64;
    failure @10 :Wireless.Failure;
    reason @11 :UInt16;
    # Set while the radio's hardware kill switch holds it off, apart from `off`.
    radioOff @12 :Bool;
    rate @13 :Wireless.Rate;
    # What became of the frames it received and those it was given to send, as of the last time they
    # were read: each status that reads now, and each change.
    received @14 :Wireless.Received;
    sent @15 :Wireless.Sent;
  }

  # One network a scan heard, through its strongest access point. A network hiding its name that no
  # probe named has an empty `ssid` and is listed once per access point.
  struct Network {
    ssid @0 :Data;
    security @1 :Wireless.Security;
    signal @2 :Int16;
    channel @3 :Wireless.Channel;
    bitsPerSecond @4 :UInt64;
    accessPoints @5 :UInt16;
    known @6 :Bool;
  }

  # Generations start at 1; 0 reads now, and measures each radio's signal and rate afresh. A
  # matching generation waits for a change, which changes in signal and rate are not. One
  # outstanding wait per connection. `off` is set while Wi-Fi is turned off (setOff).
  status @0 (since :UInt64) -> (generation :UInt64, radios :List(Radio), known :List(Known),
                                off :Bool);

  # Scans with the radio, probing for `ssid` too when it is not empty, and lists the networks heard,
  # strongest first. kNotFound when there is no such radio; kNotReady for a named probe while joining
  # or joined, while Wi-Fi or the radio's kill switch is off, or when the radio is not managed.
  scan @1 (radio :Text, ssid :Data) -> (networks :List(Network));

  # Joins a network now, in place of whatever the radio is joined to, and remembers it once joined.
  # `passphrase` is 8 to 63 characters, or 64 hexadecimal digits giving the key itself, for
  # wpa2Personal, and empty for open. `hidden` joins by probing for the name. Replies once the radio
  # is joined, with `failure` none, or once it gives up, with the failure, when the network is not
  # remembered. kInvalid for a name or passphrase that cannot be one, or security that cannot be
  # joined; kNotFound when there is no such radio; kNotReady while Wi-Fi is off. Secret, for the
  # passphrase.
  join @2 (radio :Text, ssid :Data, security :Wireless.Security, passphrase :Text, hidden :Bool)
      -> (failure :Wireless.Failure, reason :UInt16) $Rpc.secret;

  # Leaves whatever the radio is joined to, and pauses it until the next join.
  leave @3 (radio :Text) -> ();

  # Forgets a known network, and leaves it on every radio joined to it. kNotFound when it is not
  # known.
  forget @4 (ssid :Data) -> ();

  # Turns Wi-Fi off, leaving every network and keeping every radio the service manages off, or back
  # on, when each radio joins as it would at startup. Kept in the system.wireless settings, so it
  # lasts across restarts; a laptop's wireless key toggles it.
  setOff @5 (off :Bool) -> ();

  # Joins a remembered network with its stored security, key and hidden flag, including one whose
  # autoJoin is false. Replies as join does. kNotFound for an unknown network or radio; kNotReady
  # while Wi-Fi or the radio's kill switch is off, or the radio is not managed.
  joinKnown @6 (radio :Text, ssid :Data) -> (failure :Wireless.Failure, reason :UInt16);
}
