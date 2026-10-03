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

  # Every interface, the routes they imply and the DNS servers to ask, in preference order.
  # Generations start at 1; 0 reads now. A matching generation waits for a change. One outstanding
  # wait per connection.
  configuration @0 (since :UInt64)
    -> (generation :UInt64, interfaces :List(Interface), routes :List(Route),
        dnsServers :List(Address));

  # Sends an ICMP echo request from the service and waits for the reply. kTimedOut if none came,
  # kNotFound if no route reaches the destination.
  echo @1 (destination :Address, timeoutMilliseconds :UInt32) -> (roundTripMicroseconds :UInt64);
}
