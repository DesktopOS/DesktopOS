@0x9cfb0a2d9b38aa0c;

using Rpc = import "/base/rpc/desktop.capnp";

# The network service, reached by opening "network". Holding a channel is the authority to use the
# network as far as the caller's scopes reach: `internet` and `local`, and loopback within its
# sandbox. The scope `tunnel` lets the caller provide one, and `providers` see how those that do are
# doing. See services/network.md#reach.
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

  # A DNS server: where it is and the port it answers on, 53 unless the settings named another.
  struct DnsServer {
    address @0 :Address;
    port @1 :UInt16;
  }

  # Where an interface address came from.
  enum Origin {
    loopback @0;
    dhcp @1;
    static @2;
    linkLocal @3;
    autoconfigured @4;
    # Given by the tunnel's provider.
    tunnel @5;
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
    # "loopback", the name of the device it is bound to, such as "ethernet/0", or a tunnel's, such as
    # "tunnel/0".
    name @0 :Text;
    # The MAC address; empty for loopback and tunnels.
    hardwareAddress @1 :Data;
    mtu @2 :UInt32;
    link @3 :Link;
    addresses @4 :List(InterfaceAddress);
    # What this interface's own configuration supplied, or the tunnel's provider, in preference order.
    dnsServers @5 :List(DnsServer);
    # lwIP's number for the interface, from 1, kept for as long as the interface exists. The C
    # library's if_nametoindex() reports it.
    index @6 :UInt32;
    # For a tunnel, the domains whose names its servers are asked about, every name when there are
    # none, and the domains a name without a dot is looked up in. See
    # services/network.md#names-in-tunnels.
    dnsDomains @7 :List(Text);
    searchDomains @8 :List(Text);
  }

  struct Route {
    destination @0 :Address;
    prefixLength @1 :UInt8;
    union {
      # The destination is on the interface's own link, or through the tunnel the interface is.
      direct @2 :Void;
      gateway @3 :Address;
    }
    interface @4 :Text;
  }

  # Frames each device interface moved, counted by the service. Receive drops are frames lwIP
  # refused, and send drops frames with no transmit buffer to hand, of which TCP keeps its own and
  # sends them once there is one. `overruns` are the driver's: frames that never reached the service,
  # as Ethernet.receive reports them. For a tunnel the frames are packets, receive drops include
  # those its provider may not send (services/network.md#tunnels), and send drops are packets its
  # provider's ring had no room for.
  struct InterfaceCounters {
    name @0 :Text;
    receivedFrames @1 :UInt64;
    receivedBytes @2 :UInt64;
    receiveDrops @3 :UInt64;
    sentFrames @4 :UInt64;
    sentBytes @5 :UInt64;
    sendDrops @6 :UInt64;
    overruns @7 :UInt64;
    # TCP acknowledgments left unsent because a later one, sent in their place, says as much.
    mergedAcknowledgments @8 :UInt64;
  }

  # What TCP segments carrying data on open connections found, since the service started. Frames
  # lost anywhere between the sender and the service show here, whoever lost them.
  struct TcpOrderCounters {
    # Times a segment was the first to arrive past the next byte expected: a loss, or a reordering.
    gaps @0 :UInt64;
    # Segments that arrived past the next byte expected, the first among them.
    outOfOrder @1 :UInt64;
    # Segments with nothing not already received, which the sender need not have sent again.
    duplicates @2 :UInt64;
  }

  # What TCP had to send again on every connection, since the service started: data or a SYN the
  # other end had not acknowledged. `fast` counts segments sent again at once because later ones were
  # acknowledged, and wraps at 32 bits. `timeouts` counts the times a connection waited out its
  # retransmission timer, which stalls it for at least a second.
  struct TcpRetransmissions {
    fast @0 :UInt64;
    timeouts @1 :UInt64;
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

  # Every interface, the routes they imply or were given, and the DNS servers to ask, in preference
  # order, about a name in no tunnel's domain. `searchDomains` are the search domains in which those
  # servers are asked too. The two are what a resolver with one list of servers can use. The routes
  # are not in the order they are tried (services/network.md#routing). `localName` is what other
  # machines on the local network find this one by, such as "desktop.local", or empty while they
  # cannot.
  # Generations start at 1; 0 reads now. A matching generation waits for a change, to this or to what
  # `providers` answers. One outstanding wait per connection.
  configuration @0 (since :UInt64)
    -> (generation :UInt64, interfaces :List(Interface), routes :List(Route),
        dnsServers :List(DnsServer), searchDomains :List(Text), localName :Text);

  # Sends an ICMP or ICMPv6 echo request from the service and waits for the reply. kTimedOut if
  # none came, kNotFound if no route reaches the destination, kInvalid for a link-local IPv6
  # destination, since an Address names no interface, kAccessDenied for one the caller may not
  # reach.
  echo @1 (destination :Address, timeoutMilliseconds :UInt32) -> (roundTripMicroseconds :UInt64);

  # Device interfaces' and tunnels' counters since each was created, and protocols' since the service
  # started. Loopback is not counted as an interface.
  counters @2 () -> (interfaces :List(InterfaceCounters), protocols :List(ProtocolCounters),
                     tcpOrder :TcpOrderCounters, tcpRetransmissions :TcpRetransmissions);

  enum Family {
    ipv4 @0;
    ipv6 @1;
  }

  enum SocketType {
    # TCP.
    stream @0;
    # UDP.
    datagram @1;
  }

  # Opens a socket. `socket` is its Socket channel; `pages` holds the layout in
  # user-include/network/socket.h, to be mapped read/write; `event` is the client's end of the pair
  # both sides signal. The socket lasts until the channel closes. See services/network.md#sockets.
  socket @3 (family :Family, type :SocketType)
    -> (socket :UInt32 $Rpc.handle(channel) $Rpc.speaks("Socket"),
        pages :UInt32 $Rpc.handle(pageset), event :UInt32 $Rpc.handle(event));

  # A host name's addresses of the families asked for, in the order to try them, and the name they
  # belong to after any aliases. The service asks the DNS servers `configuration` lists, a tunnel's
  # about the names in its domains, and keeps answers for as long as their records allow. A caller
  # with the `local` scope has the machines on the local network asked about a name ending in
  # ".local" first (services/network.md#local-names). A name without a dot is looked up in the search
  # domains first. localhost and the names under it are this machine's loopback addresses. kNotFound when the name does not exist or has no address of those
  # families, kInvalid when it cannot be a name or no family was asked for, kNotReady when there are
  # no DNS servers, kTimedOut when none answered, kUnexpected when every one that answered failed,
  # kNoMemory when too many lookups are outstanding, and kAccessDenied when a caller without the
  # `internet` scope asks about anything but a numeric address, localhost or, with the `local` scope,
  # a name in a tunnel's domain or one ending in ".local".
  resolve @4 (name :Text, ipv4 :Bool, ipv6 :Bool)
    -> (canonicalName :Text, addresses :List(Address));

  # The name an address's reverse (PTR) record gives, with resolve's failures.
  resolveAddress @5 (address :Address) -> (name :Text);

  # An exchange with a time server that set the clock.
  struct TimeSample {
    # The server as the settings name it, such as "pool.ntp.org" or "192.0.2.1:1123".
    server @0 :Text;
    address @1 :Address;
    port @2 :UInt16;
    stratum @3 :UInt8;
    # How far the clock was behind the server's; negative when it was ahead. Offsets under a
    # millisecond are recorded but not applied.
    offsetMicroseconds @4 :Int64;
    # The round trip, less the time the server held the request.
    delayMicroseconds @5 :Int64;
    # When, in microseconds since the epoch on the corrected clock.
    whenMicroseconds @6 :UInt64;
  }

  # Whether the service sets the clock and the servers it asks, as the settings last applied name
  # them; whether it has set the clock since it started, and the last exchange that did.
  time @6 ()
    -> (enabled :Bool, servers :List(Text), synchronized :Bool, last :TimeSample);

  # Asks the time servers in order now, once any round already asking has finished, and returns
  # the exchange that set the clock. kNotReady when synchronization is off or no servers are named,
  # kAccessDenied when the service may not set the clock; otherwise a round that sets nothing fails as
  # its last attempt did: kNotFound for a name that did not resolve or an address with no route,
  # kTimedOut for a server that did not answer, kUnexpected for an unusable answer.
  synchronize @7 () -> (last :TimeSample);

  # Opens a tunnel, whose provider the caller becomes: the packets this machine sends into it are the
  # caller's to deliver. `tunnel` is its Tunnel channel; `pages` holds the layout in
  # user-include/network/tunnel.h, to be mapped read/write; `event` is the provider's end of the pair
  # both sides signal. The tunnel lasts until the channel closes. Failures are errno values: EACCES
  # without the `tunnel` scope, ENOSPC when there are as many tunnels as the service allows.
  tunnel @8 ()
    -> (tunnel :UInt32 $Rpc.handle(channel) $Rpc.speaks("Tunnel"),
        pages :UInt32 $Rpc.handle(pageset), event :UInt32 $Rpc.handle(event));

  # How a tunnel provider that the settings name is doing.
  enum ProviderState {
    # Not running yet: the person may have its review sheet to answer, or it failed and is about to be
    # started again.
    starting @0;
    running @1;
    # It ended without failing. This and the states after it last until the settings change.
    ended @2;
    # The person declined it, or its use of `network:tunnel`.
    declined @3;
    # No tunnel provider is installed there.
    missing @4;
    # It failed too often to be started again.
    failed @5;
  }

  struct Provider {
    # Its program's path, as the settings name it.
    path @0 :Text;
    state @1 :ProviderState;
    # Whether a tunnel of its has an interface.
    connected @2 :Bool;
    # The page where a person signs in to its network, while it asks for that (Tunnel.signIn).
    signIn @3 :Text;
  }

  # The tunnel providers that system.network's `tunnels` names, in no particular order
  # (services/network.md#providers). Generations are `configuration`'s, and so is the wait, of which a
  # connection has one for both. kAccessDenied without the `providers` scope.
  providers @9 (since :UInt64) -> (generation :UInt64, providers :List(Provider));

  # A service another machine on the local network announces.
  struct LocalService {
    # What the machine calls it, for a person to read.
    name @0 :Text;
    # The machine's name, ending in ".local".
    host @1 :Text;
    port @2 :UInt16;
  }

  # The services of a type, such as "_smb._tcp", that machines on the local network announce, by
  # name. The first call starts looking, so it may answer with none, and looking goes on until the
  # connection closes or asks for another type. 0 reads now; a matching generation waits for a
  # change. One outstanding wait per connection. kAccessDenied without the `local` scope, kInvalid
  # for what is not a type.
  services @10 (type :Text, since :UInt64) -> (generation :UInt64, services :List(LocalService));

  # Announces a service of the caller's to the local network, of a type and at a port, under this
  # machine's name, until the connection closes. Nothing is announced while the machine has no
  # `localName`. kAccessDenied without the `local` scope, kInvalid for what is not a type or port, or
  # for more services than a connection may announce.
  announce @11 (type :Text, port :UInt16) -> ();
}

# One socket, from Network.socket or Socket.accept. Data never passes through these calls: it moves
# through the rings in the socket's pages. Every call answers at once; whatever has to wait (a
# connection completing, one arriving to accept) is reported on the event and in the pages' state.
# Failures are errno values, such as EADDRINUSE or ENOTCONN, and EACCES where the socket's
# connection may not reach (services/network.md#reach).
interface Socket {
  struct Endpoint {
    address @0 :Network.Address;
    port @1 :UInt16;
  }

  enum Option {
    # SO_REUSEADDR, set before bind.
    reuseAddress @0;
    # SO_KEEPALIVE, stream sockets only.
    keepAlive @1;
    # TCP_NODELAY: sends without waiting to fill a segment.
    noDelay @2;
    # SO_BROADCAST, datagram sockets only.
    broadcast @3;
    # IP_TOS for IPv4 and IPV6_TCLASS for IPv6: the header's traffic class, 0 to 255, for what the
    # socket sends.
    trafficClass @4;
  }

  # Port zero picks an unused port.
  bind @0 (local :Endpoint) -> ();

  # A stream socket starts connecting and answers; the state's connected or failed flag says how it
  # ended. A datagram socket records the peer it sends to and accepts from, and is done. Either fails
  # with ENETUNREACH when no route reaches the peer.
  connect @1 (remote :Endpoint) -> ();

  # Stream sockets only. An unbound socket is bound to an unused port first.
  listen @2 (backlog :UInt32) -> ();

  # Takes the oldest connection that arrived on a listening socket, with the same handles
  # Network.socket returns. EAGAIN when none is waiting; the readable bit says one is.
  accept @3 ()
    -> (socket :UInt32 $Rpc.handle(channel) $Rpc.speaks("Socket"),
        pages :UInt32 $Rpc.handle(pageset), event :UInt32 $Rpc.handle(event), remote :Endpoint);

  # Ends receiving, sending or both. Bytes already in the transmit ring are sent before the end of
  # the stream.
  shutdown @4 (receive :Bool, send :Bool) -> ();

  # The local endpoint, and the remote one when `connected`. A connected datagram socket that was
  # never bound gives the address its route sends from.
  names @5 () -> (local :Endpoint, remote :Endpoint, connected :Bool);

  # Every option but trafficClass is a flag, set by any nonzero value and reported as 0 or 1.
  setOption @6 (option :Option, value :Int32) -> ();
  getOption @7 (option :Option) -> (value :Int32);
}

# One tunnel, from Network.tunnel. Packets never pass through these calls: they move through the rings
# in the tunnel's pages. See services/network.md#tunnels.
interface Tunnel {
  struct Prefix {
    address @0 :Network.Address;
    length @1 :UInt8;
  }

  # Replaces the tunnel's configuration: its MTU, this machine's addresses in it, at most one of each
  # family, the prefixes routed into it, and what it says of names: the DNS servers to ask on port 53,
  # the domains whose names they are asked about, every name when there are none, and the domains a
  # name without a dot is looked up in. Answers with the interface's name and index, or an empty name
  # and zero when it was given no address, which leaves the tunnel without an interface. Nothing
  # changes on failure, which is an errno value: EINVAL for an MTU out of range, an address an
  # interface may not have, two of one family, a route that is not a prefix or whose family has no
  # address, a server that is not a unicast address beyond this machine and its links, a domain that
  # is not a name, domains without servers, or servers or search domains without an address;
  # EADDRINUSE for an address another interface has; ENOSPC for more routes or domains than the
  # service keeps for every tunnel together, or more servers than it asks for one.
  configure @0 (mtu :UInt32, addresses :List(Network.Address), routes :List(Prefix),
                dnsServers :List(Network.Address), dnsDomains :List(Text), searchDomains :List(Text))
    -> (name :Text, index :UInt32);

  # Says that a person has to sign in to the tunnel's network, and at which page, or with no URL that
  # none has to. The system shows it with the provider and opens it when the person asks; nothing is
  # opened by itself. Fails with EINVAL for anything but an http or https URL in printable ASCII, of at
  # most 4096 characters (open::Intent::kMaximumUrl).
  signIn @1 (url :Text) -> ();
}
