@0x8dbe7735bff707ef;

using Rpc = import "/base/rpc/desktop.capnp";

# The wireless device class: the control half of a Wi-Fi radio, whose frames move through the
# ethernet class like any other interface's. A client reaches it through Ethernet.wireless on the
# device that carries the radio's frames. It is mechanism: which network to join, and when, is the
# wireless service's. See drivers/wireless.md.

interface Wireless {
  enum Band {
    band2Ghz @0;
    band5Ghz @1;
    band6Ghz @2;
  }

  # What a network asks of a station joining it, as its beacons advertise.
  enum Security {
    open @0;
    wep @1;
    # WPA2 with a pre-shared key, including networks that also offer WPA3.
    wpa2Personal @2;
    # WPA3 with SAE only. Listed in scans; joining needs a supplicant (drivers/wireless.md, Later).
    wpa3Personal @3;
    # 802.1X. Listed in scans; joining needs a supplicant.
    enterprise @4;
  }

  struct Channel {
    number @0 :UInt16;
    # The center frequency in MHz.
    frequency @1 :UInt32;
    band @2 :Band;
    # Whether regulatory rules forbid transmitting before hearing an access point on it, so a scan
    # only listens.
    passive @3 :Bool;
  }

  # One access point a scan heard. `signal` is in dBm. `bitsPerSecond` is the fastest rate both
  # ends support, before the radio measures what the link sustains.
  struct Network {
    ssid @0 :Data;
    bssid @1 :Data;
    channel @2 :Channel;
    signal @3 :Int16;
    security @4 :Security;
    bitsPerSecond @5 :UInt64;
  }

  enum Standard {
    # 802.11a, b or g.
    legacy @0;
    # 802.11n (HT).
    ht @1;
    # 802.11ac (VHT).
    vht @2;
    # 802.11ax (HE).
    he @3;
  }

  # How the radio transmits to its access point, as its rate selection last chose. `mcs` and
  # `streams` are zero for legacy rates, and with a radio that says only its speed; `width` is the
  # channel width in MHz; `shortGuard` is whether the guard interval is the standard's shortest,
  # 0.4 us for 802.11n and 802.11ac and 0.8 us for 802.11ax. The aggregation counts are the traffic classes with a block acknowledgment
  # agreement in each direction, whose frames travel in aggregates.
  struct Rate {
    standard @0 :Standard;
    mcs @1 :UInt8;
    streams @2 :UInt8;
    width @3 :UInt16;
    shortGuard @4 :Bool;
    transmitAggregation @5 :UInt8;
    receiveAggregation @6 :UInt8;
  }

  # What became of the frames the radio received since its driver started. `frames` were handed on
  # to the frame path, apart from `dropped`, which arrived when the frame path had no buffer for
  # them or faster than the driver could hand them over. The next four count data frames refused for
  # their protection: ones that failed to decrypt or verify, replays of ones already received, ones
  # that came unprotected on a protected network, and ones that came before the key handshake
  # finished. `keyMessages` counts key handshake messages from the access point, including each
  # group key renewal, and `keyRefused` those refused as replays or for a bad MIC. `errors` is the
  # driver's count of receive errors, which includes some refusals again. `duplicates` had arrived
  # before and `late` came after their place in a block acknowledgment session was given up on; both
  # are dropped. The 32-bit counts wrap.
  struct Received {
    frames @0 :UInt64;
    dropped @1 :UInt64;
    undecryptable @2 :UInt32;
    replayed @3 :UInt32;
    unprotected @4 :UInt32;
    unauthorized @5 :UInt32;
    keyMessages @6 :UInt32;
    keyRefused @7 :UInt32;
    errors @8 :UInt64;
    duplicates @9 :UInt32;
    late @10 :UInt32;
  }

  # What became of the frames given to the radio to send since its driver started. `frames` were
  # queued, `dropped` found the queue full, and `errors` could not be sent, or were sent outside an
  # aggregate without an acknowledgment. `aggregated` counts frames sent in aggregates, each as often
  # as it was sent, and `acknowledged` those the access point confirmed, so the difference was sent
  # again or lost, and `aggregates` the aggregates they went in. `finished` counts the frames the
  # hardware was done with, `microseconds` how long it had them in all and `longestMicroseconds` the
  # longest it had one. Those from `aggregated` on are zero from a driver that does not count them,
  # which iwm does not.
  struct Sent {
    frames @0 :UInt64;
    dropped @1 :UInt64;
    errors @2 :UInt64;
    aggregated @3 :UInt64;
    acknowledged @4 :UInt64;
    aggregates @5 :UInt64;
    finished @6 :UInt64;
    microseconds @7 :UInt64;
    longestMicroseconds @8 :UInt64;
  }

  enum State {
    # Not joined to anything and not trying to.
    idle @0;
    # Authenticating, associating or completing the key handshake.
    joining @1;
    # Frames flow; the ethernet side reports the link up.
    joined @2;
  }

  # Why the radio is not joined to the network it was asked to join.
  enum Failure {
    none @0;
    # No access point with that network name answered.
    notFound @1;
    # The access point refused authentication or association; `reason` holds its status code.
    rejected @2;
    # The access point stopped answering partway through joining.
    noAnswer @3;
    # The key handshake failed, as it does when the passphrase is wrong.
    wrongKey @4;
    # The access point ended the association; `reason` holds its reason code.
    deauthenticated @5;
    # Beacons stopped arriving.
    lost @6;
  }

  # The radio's address, the channels it may use where it is, and the security it can join.
  info @0 () -> (address :Data, channels :List(Channel), security :List(Security));

  # Scans every channel, and replies with what the scan heard once it ends. While joined, replies
  # with what the radio has heard, without leaving the network. With `ssid`, the scan also probes
  # for that name, which finds a network that leaves its name out of its beacons, without joining
  # it; that needs a radio that is not joining or joined, and answers kNotReady otherwise. A network
  # heard only by its beacons while hiding its name is listed with an empty `ssid`. With
  # `frequencies` (MHz) and no `ssid`, the scan covers only those of the radio's channels, where its
  # driver can limit a scan and one of them is the radio's; what the radio heard elsewhere before is
  # listed too. One scan runs at a time; a second caller waits for the running scan, and shares its
  # result if it asked for the same name and channels.
  scan @1 (ssid :Data, frequencies :List(UInt16)) -> (networks :List(Network));

  # Joins the network named `ssid`, through the access point `bssid` if it is not empty, or the
  # strongest one heard otherwise. `pmk` is the 32-byte pairwise master key for wpa2Personal, which
  # for a passphrase is PBKDF2-SHA1 of it with the network name, 4096 rounds; the radio never sees
  # the passphrase. Replies once joining has started; status reports how it ends. Asking to join
  # replaces any earlier request. Secret, for the key.
  join @2 (ssid :Data, bssid :Data, security :Security, pmk :Data) -> () $Rpc.secret;

  # Leaves the network, and stops trying to join one.
  leave @3 () -> ();

  # Generations start at 1; 0 reads now. A matching generation waits for a change. `ssid` is the
  # network asked for, and the rest describe the access point joined, or being joined. `reason` is
  # the 802.11 status or reason code behind `failure`, zero if there is none. `radioOff` is set
  # while a kill switch turns the radio off. `bitsPerSecond` and `rate` describe how it transmits.
  # Signal, rate and aggregation change constantly and do not advance the generation; reading now
  # measures them afresh. `received` and `sent` are read afresh with every reply, and do not advance
  # the generation either. One outstanding wait per connection.
  status @4 (since :UInt64) -> (generation :UInt64, state :State, ssid :Data, bssid :Data,
                                channel :Channel, signal :Int16, bitsPerSecond :UInt64,
                                failure :Failure, reason :UInt16, radioOff :Bool, rate :Rate,
                                received :Received, sent :Sent);
}
