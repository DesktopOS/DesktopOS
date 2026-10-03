@0x9cfb0a2d9b38aa0c;

# The network service, reached by opening "network". Holding a channel is the authority to use the
# network. See services/network.md.
interface Network {
  # Addresses are always this union, never an integer, so IPv6 needs no new methods.
  struct Address {
    union {
      # Four bytes, most significant first.
      ipv4 @0 :Data;
      # Sixteen bytes, most significant first.
      ipv6 @1 :Data;
    }
  }

  # Where an interface address came from.
  enum Origin {
    loopback @0;
    dhcp @1;
    static @2;
    linkLocal @3;
    autoconfigured @4;
  }

  struct InterfaceAddress {
    address @0 :Address;
    prefixLength @1 :UInt8;
    origin @2 :Origin;
  }

  enum Link {
    down @0;
    connecting @1;
    up @2;
  }

  struct Interface {
    # "loopback", or the name of the device it is bound to, such as "ethernet/0".
    name @0 :Text;
    # The MAC address; empty for loopback.
    hardwareAddress @1 :Data;
    mtu @2 :UInt32;
    link @3 :Link;
    addresses @4 :List(InterfaceAddress);
    # What this interface's own configuration supplied, in preference order.
    dnsServers @5 :List(Address);
  }

  struct Route {
    destination @0 :Address;
    prefixLength @1 :UInt8;
    union {
      # The destination is on the interface's own link.
      direct @2 :Void;
      gateway @3 :Address;
    }
    interface @4 :Text;
  }

  # Frames each device interface moved, counted by the service. Drops are frames the service had to
  # discard: received ones lwIP refused, and sent ones with no transmit buffer to hand.
  struct InterfaceCounters {
    name @0 :Text;
    receivedFrames @1 :UInt64;
    receivedBytes @2 :UInt64;
    receiveDrops @3 :UInt64;
    sentFrames @4 :UInt64;
    sentBytes @5 :UInt64;
    sendDrops @6 :UInt64;
  }

  # One protocol's packets, as lwIP counts them across every interface, in 32-bit counters that
  # wrap. `errors` sums checksum, length, memory, routing, protocol and option errors.
  struct ProtocolCounters {
    # "arp", "ipv4", "icmp", "udp", "tcp", "ipv6", "icmpv6" or "nd".
    name @0 :Text;
    sent @1 :UInt64;
    received @2 :UInt64;
    forwarded @3 :UInt64;
    dropped @4 :UInt64;
    errors @5 :UInt64;
  }

  # Every interface, the routes they imply and the DNS servers to ask, in preference order.
  # Generations start at 1; 0 reads now. A matching generation waits for a change. One outstanding
  # wait per connection.
  configuration @0 (since :UInt64)
    -> (generation :UInt64, interfaces :List(Interface), routes :List(Route),
        dnsServers :List(Address));

  # Sends an ICMP or ICMPv6 echo request from the service and waits for the reply. kTimedOut if
  # none came, kNotFound if no route reaches the destination, kInvalid for a link-local IPv6
  # destination, since an Address names no interface.
  echo @1 (destination :Address, timeoutMilliseconds :UInt32) -> (roundTripMicroseconds :UInt64);

  # Device interfaces' counters since each interface was created, and protocols' since the service
  # started. Loopback is not counted as an interface.
  counters @2 () -> (interfaces :List(InterfaceCounters), protocols :List(ProtocolCounters));
}
