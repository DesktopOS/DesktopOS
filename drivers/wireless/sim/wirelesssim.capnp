@0xca743d114fdd8043;

using Rpc = import "/base/rpc/desktop.capnp";

# The simulated radio's own controls, which a test uses to arrange the air around the station:
# access points to add and remove, how strongly each is heard, when to change group keys, and the
# station's kill switch. Served
# on the name wirelesssim by the WirelessSim driver, which exists only in test builds. See
# drivers/wireless.md, Testing under QEMU.

interface WirelessSim {
  # Starts an access point serving `ssid` on `channel` (1, 6, 11, 36, 40, 44 or 48), with WPA2-PSK
  # and the 32-byte `pmk`, or open when `pmk` is empty, heard by the station at `signal` dBm. A
  # `hidden` one leaves its name out of its beacons and answers only probes that name it. `uplink`
  # is the hardware address of an ethernet device the access point bridges to, or empty for none;
  # access points naming the same one share it, as the access points of one network share a wired
  # network, and the first claims it, so it must be free then. kInvalid for an unknown channel,
  # kNotFound for an uplink no device has, and kNotReady when another program holds it.
  addAccessPoint @0 (ssid :Data, channel :UInt16, pmk :Data, uplink :Data, signal :Int16,
                     hidden :Bool) -> (bssid :Data) $Rpc.secret;

  # Stops the access point, as when one is switched off, and releases its uplink once no other
  # access point shares it.
  removeAccessPoint @1 (bssid :Data) -> ();

  # How strongly the station hears the access point, in dBm; zero puts it out of range.
  setSignal @2 (bssid :Data, signal :Int16) -> ();

  # Gives the access point's stations a new group key.
  rekey @3 (bssid :Data) -> ();

  # Sets the station's radio kill switch, as a laptop's hardware switch: on stops the radio and
  # keeps it from starting, and off lets it start again, rejoining what it was asked to join.
  setKillSwitch @4 (on :Bool) -> ();

  # Ends the driver's program with exit `code`, as a driver that failed, for checking that the
  # Device Manager offers its device again (see drivers/README.md#when-a-driver-ends). Never
  # answered.
  fail @5 (code :Int64) -> ();
}
