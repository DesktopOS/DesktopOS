# Networking

Networking runs from the `ethernet` device class and its drivers, described in
[Ethernet devices](../drivers/ethernet.md) and [Wi-Fi](../drivers/wireless.md),
through the network service to BSD sockets, host name lookups and the clock. The
ports that build on it are [OpenSSL](../ports/openssl/README.md) with its trust
store, [curl](../ports/curl/README.md), Python's network, TLS and compression
modules ([python](../ports/python/README.md)), and the
[OpenSSH](../ports/openssh/README.md) client. [Later](#later) lists what is
proposed.

## Shape

```text
applications (curl, ssh, python)
  libc sockets, getaddrinfo, poll      library/base-cpp + mlibc sysdeps
        | Network / Socket channels (control, Cap'n Proto)
        | per-socket shared rings + readiness event (data)
        v
network service                        lwIP, one executor thread
  interfaces, routing, DHCP, SLAAC, ARP/ND, loopback, DNS resolver, mDNS, SNTP client
        | Ethernet channel per device (control, Cap'n Proto)
        | driver-owned shared frame pools (data)
        v
drivers: wired Ethernet and Wi-Fi, both through the ethernet class
```

A [tunnel](#tunnels) is an interface with a program in the driver's place, which exchanges IP packets
with the service over a `Tunnel` channel and shared rings.

Three boundaries carry the design:

1. **The `ethernet` device class.** A driver moves Ethernet II frames and reports
   link state. It knows nothing about IP. A Wi-Fi driver implements the same
   class for its data path, since 802.11 data is presented to a host stack as
   Ethernet frames on every mainstream system.
2. **The network service.** One process owns every interface, the TCP/IP stack,
   address configuration and the socket table. Holding a `Network` channel is
   the authority to use the network, as far as the scopes the Loader gave it
   with the channel [reach](#reach).
3. **The socket protocol.** libc implements BSD sockets as descriptors over a
   `Socket` channel. Data moves through shared memory; waiting happens on a
   kernel object, never inside an RPC held under the descriptor table lock.

## The network service

[services/network](network/network.cpp) hosts lwIP 2.2.1 (`external/lwip`) with
`NO_SYS=1` on its one executor thread; [lwipopts.h](network/lwipopts.h) is its
configuration. It speaks [Network](network/network.capnp) on the name `network`,
and its manifest's `"start": "boot"` has the Loader start it once drivers have been
offered their devices, so interfaces get addresses without waiting for a caller.

- **Interfaces.** The service follows the `ethernet` class through
  `DeviceRegistry.watch` and gives each device a netif ([interface.cpp](network/interface.cpp)).
  It claims the device's frame path, wraps each received frame in a custom pbuf
  over the driver's buffer, and returns the buffer when lwIP frees the pbuf, with
  the next `receive` or in a `release` of its own. It keeps the device's transmit
  buffers acquired ahead of time and copies each outgoing frame into one, so
  sending never waits on the driver. A frame with no buffer to hand is refused: lwIP
  keeps the TCP segments and acknowledgments that were, the interface has each such
  connection send again as soon as buffers come back, and anything else is lost.
  lwIP acknowledges every second TCP segment, so a batch of received frames makes
  several acknowledgments of one connection. One still waiting to be sent is replaced by
  the next, if neither carries anything but a higher acknowledgment number than the
  last ([acknowledgments.cpp](network/acknowledgments.cpp)); duplicate and selective
  acknowledgments are all sent.
  An interface that has gone five seconds without one, so the driver has stopped
  giving buffers back, logs a warning once. It names how long ago frames last
  arrived, and whether the driver's replies are waiting unread on the channel or
  the channel has ended. When buffers come back it logs how many frames it dropped
  meanwhile. Together with the driver's own warnings
  ([Stalls](../drivers/ethernet.md#stalls)), this shows where frames stopped. A
  withdrawn device's netif is removed. A loopback interface always exists.
- **Addressing.** Each interface uses DHCPv4 unless the `system.network` settings
  ([settings.json](network/settings.json)) say otherwise. Entries under
  `interfaces` are keyed by hardware address, such as
  `[interfaces."52:54:00:12:34:56"]`, and can disable an interface, which leaves
  its device for other programs, give it a static address, prefix length and
  gateway, or name DNS servers in place of DHCP's, IPv4 or IPv6 and each with an
  optional port, such as `192.0.2.53:5353` or `[2001:db8::53]:5353`. Changes apply
  while the service runs. DHCP tells the server the [host name](#the-host-name).
  Address conflict detection is off, since it delays every lease
  by seconds. The service asks DHCP for DNS servers explicitly; QEMU's server sends
  them unasked, so only a real network shows a missing request.
- **IPv6.** Each interface takes a link-local address from its hardware address
  and autoconfigures addresses in the prefixes routers advertise (SLAAC), after
  duplicate address detection. There is no DHCPv6. DNS servers that router
  advertisements name in RDNSS options (RFC 8106) are recorded per interface, at
  most three, until their lifetime ends or the link goes down. The service reads
  them from advertisements itself, since lwIP's RDNSS support only feeds its own
  resolver.
- **DNS servers.** Recorded per interface from DHCP's option 6 through lwIP's
  option hook and from router advertisements, DHCP's first, or taken from the
  settings in place of both. DHCP's apply while a lease is held, and are taken
  from each reply, so a renewal or a reconnect that keeps the address updates
  them too. An interface keeps its lease while its link is down, but its servers
  are left out until the link is back. `configuration` lists them, each with
  its port, with the default interface's first, and the service's own
  [resolver](#name-resolution) asks them in that order; lwIP's resolver is not
  built. A [tunnel's](#names-in-tunnels) are its provider's to give.
- **Timers.** lwIP's timeouts are kept by the service
  ([timeouts.cpp](network/timeouts.cpp), with `LWIP_TIMERS_CUSTOM`), so a cyclic timer
  runs only while it has something to count down. TCP's 250 ms timer runs while there
  are active or TIME-WAIT connections, as lwIP runs it. IGMP's and MLD's 100 ms timers run
  while a group's report is delayed, and DHCP's 500 ms timer while a request waits for its
  answer. ARP's, neighbor discovery's and the two reassembly timers run every second,
  together, and DHCP's coarse timer every minute. So an idle service wakes once a
  second; lwIP's own list would wake it ten times. lwIP changes what a timer has to do
  only when the service calls into it, after which the service pokes its timer task
  ([stack.h](network/stack.h)), which starts and stops the cyclic timers before it
  sleeps. It delivers loopback traffic after running the timeouts, so a timeout's
  loopback packets do not wait for the next wake.
- **`configuration(since)`** reports interfaces, addresses and their origin,
  routes, DNS servers and this machine's [local name](#local-names), and waits for a change
  with the generation pattern. Each
  interface carries lwIP's index for it, from 1, kept while the interface exists. The C
  library's `getifaddrs()` ([ifaddrs.cpp](../library/base/mlibc/ifaddrs.cpp)) reports
  each interface's addresses from it, and `if_nametoindex()`, `if_indextoname()` and
  `if_nameindex()` its names and indexes.
  **`echo`** sends an ICMP or ICMPv6 echo request from the service and waits for
  the reply; a link-local IPv6 destination is refused, since an address in the
  schema names no interface. **`counters`** reports per-interface traffic and
  lwIP's protocol counters, which the [Stats service](stats.md#network) relays to
  `sysctl net.*`. It also reports, for `net counters` alone, each driver's
  [overruns](../drivers/ethernet.md#the-frame-path) and the TCP segments that arrived
  past a gap or a second time, which a hook on lwIP's input counts, and what TCP had to
  send again: segments resent at once because later ones were acknowledged, which lwIP
  counts, and retransmission timeouts, which the service counts as it runs lwIP's timer
  ([timeouts.cpp](network/timeouts.cpp)). Frames a driver
  counts as overruns were lost on this machine; gaps with no overruns mean data was lost
  or reordered before it, or by a device that does not say.
- **`net`** ([apps/network/net.cpp](../apps/network/net.cpp)) prints the
  configuration, `net ping HOST` sends echoes through the service,
  `net lookup HOST` shows what the resolver answers for a name or an address,
  `net time` shows the time servers and the exchange that last set the clock (`net time sync`
  asks them now), `net counters` shows what each interface moved and lost, how TCP's
  data arrived and what it sent again, and `net connect HOST PORT` is a TCP client over the C library's sockets: it sends
  standard input, prints what comes back, half-closes at the end of input and
  exits when the other end closes. zsh cannot pipe a builtin into it, so input
  comes from an external command, such as `toybox printf`. `net wifi` shows and
  changes what the [wireless service](../drivers/wireless.md#the-wireless-service)
  joins.

The suite's `useNetwork` checks the lease of 10.0.2.15/24 from QEMU's DHCP
server, the default route through 10.0.2.2, the DNS server 10.0.2.3, link-local
and autoconfigured `fec0::/64` addresses, the DNS server `fec0::3` QEMU's router
advertisements name when the host has an IPv6 DNS server, loopback, echoes over loopback and to
10.0.2.2 and `fec0::2`, and a switch to static addressing with a DNS override and
back. `useNetworkUtilities` runs `net`, `net ping`, `net lookup`, `net connect` (refused on
loopback, and through the host echo server when a network is attached) and `sysctl net.*`;
on real hardware, `net connect` is the hand check for TCP. `useEthernet` disables its
interface in these settings to test the driver directly; see
[Ethernet devices](../drivers/ethernet.md#testing).

## Routing

A packet leaves through the first of these that applies:

1. **This machine.** A destination that is one of the machine's own addresses loops back on the
   interface that has it, whatever the packet's source.
2. **The source.** A packet whose source address is set leaves through the interface that has that
   address: one from a tunnel's address goes into that tunnel, and one from any other address into
   none. A connected TCP socket's packets always have one, so a connection stays on the interface it
   started on.
3. **The subnets the machine is on.** For IPv4, those of the device interfaces' addresses; when two
   share the destination's, as a laptop's cable and radio on one home network do, the wired one. For
   IPv6, the `/64` of each address and the prefixes routers advertise as on-link.
4. **Tunnels.** The longest prefix that holds the destination among all the [tunnels'](#tunnels)
   routes, and of the same prefix in two tunnels, the one whose tunnel had it first. No route
   carries a loopback, link-local, multicast or broadcast destination.
5. **The default interface.** For IPv4, chosen among device interfaces whose link is up and that have
   an address: one with a gateway before one without, then a wired one before a wireless one (by the
   device's `medium`), then the first. For IPv6, a router advertised on the interface the same
   preference chooses among those with a router and an address beyond link-local.

So a laptop on a cable sends through it while its radio stays joined, and moves to the radio when the
cable's link goes down, and no tunnel takes over a printer or a file server on the local network. A
tunnel carries the machine's internet traffic only when its provider gives it a route for everything.

lwIP itself knows subnets and one default interface. The rest is in the hooks it calls for each packet,
`desktopIp4Route` and `desktopIp6Route` in [interface.cpp](network/interface.cpp), and the tunnels'
routes are in a table of the service's own ([routes.cpp](network/routes.cpp)). `configuration` lists
the subnets, every tunnel's routes, and the IPv4 default route and IPv6 routers of the chosen
interfaces only, since only those carry traffic.

The host test ([routes_test.cpp](network/routes_test.cpp)) checks the table, and
[`useTunnel`](#tunnels) the order.

## Tunnels

A tunnel is an interface whose other end is a program, its provider: what the machine sends to the
tunnel's routes is the provider's to deliver, encrypted to a peer for a VPN, and what the provider
gives back arrives as if from a network. A program provides one through `TunnelProvider` in
[network/tunnel.h](../user-include/network/tunnel.h), which ships in the SDK, and needs the scope
`network:tunnel`. A bundle may declare it, and an installed one has it only once a person approves it on
its [review sheet](policy.md#the-review-sheet), since a provider sees everything routed to it. Full
access does not carry it, so nothing started from a terminal provides a tunnel.
[Providers](#providers) describes how the service keeps an installed one running.

- **Configuration.** The provider gives the tunnel an MTU, at most one address of each family, routes,
  and [DNS servers and domains](#names-in-tunnels), all replaced together by each `Tunnel.configure`. An address that stays the same keeps its
  connections. The interface appears with the first address, as `tunnel/0` or the next free number,
  goes when the provider gives it none, and goes for good when the provider closes the tunnel or ends;
  connections on its address fail then. A tunnel has no hardware address, no gateway and no DHCP, its
  addresses are on no subnet, and `configuration` gives them the origin `tunnel`. The service allows
  eight tunnels, and among them 512 routes and 256 domains of 8 KB together, so that `configuration`
  fits in one reply.
- **Packets.** The service and the provider share two rings of IP packets, 1 MB each way, with no link
  header, and an event pair that says when there are packets or room. The pages are charged to the
  provider, as a socket's are to its client. The service keeps its own indices and copies each packet
  out before it looks at it, so a provider that writes nonsense breaks only its own tunnel.
- **A full ring.** A packet with no room in the ring is refused as a device with no transmit buffer
  refuses a frame: TCP keeps it and sends again once the provider has emptied half the ring, and
  anything else is lost.
- **Other traffic comes first.** The service gives lwIP at most 64 of a tunnel's packets before it
  looks at what else has arrived, so a busy tunnel does not hold up a device's frames for longer than
  that. An interface whose traffic stays out of the tunnel does no work for it beyond the hooks' checks.
- **Providers stay outside.** No tunnel's routes apply to what a provider's own sockets send, or to the
  echoes it asks for, so the packets it sends to its peers leave by the machine's other interfaces even
  when the tunnel carries everything, and two providers cannot pass a packet between them without end.
  What it looks up is asked of the device interfaces' DNS servers, also outside the tunnels.
  The service knows a provider by the session the Loader gives with every connection a running program
  makes, so a program the provider starts is not covered. A socket bound to a tunnel's address sends
  into that tunnel whoever owns it.
- **What a provider may send.** The service drops a packet that is not for the tunnel's own address, or
  not from where the machine's reply would go into the same tunnel: a source beyond its routes, on a
  subnet the machine is on, or the machine itself. An IPv6 packet with the hop limit of 255 that neighbor
  discovery requires has it lowered, so nothing at the far end of a tunnel can pass for a neighbor or a
  router. Dropped packets count in the interface's receive drops.
- **What reaches a tunnel's address.** Only packets that came through the tunnel, and this machine. A
  packet for it that arrives on another interface is dropped, so a host on the local network cannot
  reach what listens at the address.

**Limitations.**

- A tunnel carries no multicast and no broadcast, and no packet is forwarded between interfaces.
- A VPN whose provider would reach its peers through another tunnel does not work, since no provider's
  traffic enters one.

The suite's `useTunnel` ([apps/testsuite/tunnel.cpp](../apps/testsuite/tunnel.cpp)) has a copy of
AccessProbe provide a tunnel and send back what it is given with the source and destination exchanged,
so a connection to an address in the tunnel arrives at the machine's own address in it. It checks
echoes, fragmented datagrams and 4 MB each way over TCP, on IPv4 and IPv6, then the order of routes,
[reach](#reach), the provider's own sockets, and that the tunnel ends with its provider. The copy is
also a DNS server in its tunnel, for [names](#names-in-tunnels) in its domains and then for every name,
and the suite checks which names it is asked about and by whom. It also provides tunnels itself to check refused configurations, packets a provider may not send, a full ring
and malformed ones. The drop of a packet that arrives for a tunnel's address on another interface is not
tested. Last it installs the copy as a [provider](#providers), approved ahead, turns it on, checks what
`providers` says of it, has it fail, and turns it off.

An idle tunnel costs other traffic nothing that could be measured. On 2026-12-08, on aarch64 QEMU with
HVF, a temporary test in the suite alternated eight runs of three seconds with no tunnel and eight with
an idle one of 200 routes. TCP from the host averaged 3,657 and 3,661 Mb/s, to the host 2,116 and 2,107
Mb/s, and over loopback 12.21 and 12.14 Gb/s. Runs without a tunnel differed among themselves by up to
1%, 3% and 4%.

### Names in tunnels

A provider may give the tunnel the DNS servers of the networks it leads to, with the domains whose names
they are asked about and the domains to search, as `TunnelConfiguration` in
[network/tunnel.h](../user-include/network/tunnel.h) describes. The [resolver](#name-resolution) asks
them on port 53, over the routes, so a server inside the tunnel needs one.

- **Which servers are asked** depends on the name. A tunnel with a domain the name is in is asked, the
  one with the longest such domain when there are several. A domain holds its own name and every name
  under it. An address is looked up by its name under `in-addr.arpa` or `ip6.arpa`, so a tunnel answers
  for its addresses by listing those domains. Any other name is asked of a tunnel that gives servers and
  no domains, the oldest such tunnel's, and without one of the device interfaces' servers. Only the
  chosen servers are asked: a name in a tunnel's domain goes to no other server when they fail.
- **Search domains** complete a name with no dot and no trailing dot: it is looked up in each in turn
  and then as it is, and the first that exists is the answer, even one without an address of the family
  asked about.
- **`configuration`** lists each tunnel's servers and domains with its interface. Its own `dnsServers`
  are those asked about a name in no tunnel's domain, and its `searchDomains` only those these servers
  are asked about. That is as much as one list of servers can say, and what `/etc/resolv.conf` holds.

A program with a resolver of its own therefore finds the names in a tunnel's domains only when the
tunnel answers for every name.

### Providers

An installed bundle is a tunnel provider when its `Manifest.json` has a `tunnel` section and declares
`network:tunnel`:

```json
{
  "program": "Example",
  "uses": ["network:internet", "network:tunnel"],
  "tunnel": {"arguments": ["run"]}
}
```

`arguments`, which may be left out, are passed after the program's name, within a launch entry's bounds.
As with `application`, a mistake in the section never fails a launch; `parseTunnel` in
[manifest.h](loader/manifest.h) is strict, and the [application
catalog](../user-include/applications/catalog.h) lists the providers (`Catalog::tunnels`) and reports a
section it cannot use.

The setting `system.network`'s `tunnels` names the providers to run, each by its program's path, such as
`/User/Apps/Example/Example`. Settings' [VPN page](../apps/settings/README.md#vpn) turns each on and off
there. The service ([providers.cpp](network/providers.cpp)) follows it:

- **Starting.** It asks the Open service for each, through `Open.tunnel`, which only a caller given
  `open:tunnel` may call and only this service declares. The provider is
  [opened](../library/loader.md#opened-programs) as itself, with its data directory and its secrets,
  after its review sheet if a person has not answered it, with no Terminal, so what it prints goes to the
  log. It then opens its tunnel as any program with the scope does. One named in the settings starts
  with the machine, once the user volume is mounted.
- **Ending on its own.** One that ends with a code other than zero is started again after a second, and
  twice as long after each further failure. After five within a minute it is given up on
  ([failures.h](loader/failures.h), the rule for services). One that ends with zero meant to and is left
  ended, as is one that was declined, was not approved for `network:tunnel`, or is not installed. Any
  change to the setting tries all of these again.
- **Turning one off.** A provider no longer named is asked to terminate, which a Unix program sees as
  `SIGTERM`, and ended if it has not within five seconds.
- **Stopping the machine.** The Loader asks a provider to terminate as it ends the other apps, and starts
  none from then on ([the sequence](power.md#the-sequence)).
- **If this service fails**, its providers' tunnels go with it. As it starts again it asks for each
  provider anew, and the Open service ends one still running first.
- **How each is doing** is `Network.providers` ([network.capnp](network/network.capnp)): starting,
  running, or why it is not, and whether a tunnel of its has an interface. It waits for a change as
  `configuration` does, on the same generation.
- **Signing in.** A provider whose network asks a person to sign in says at which page, with
  `TunnelProvider::signIn` on its tunnel, and says so again with no page once that is done. The page is
  part of what `providers` answers, until the tunnel closes. Nothing opens it by itself. The VPN page
  shows a button that does, and the Open service then has the person's browser show it. Whoever signs
  in there decides which network this machine joins, so `providers` needs the scope
  `network:providers`, which only the system's manifests can grant, and of the system's programs only
  Settings, besides the test suite, has it.

**Limitations.**

- A provider that has started is not checked on: one that runs without opening a tunnel is left running.

## Sockets

Programs use the BSD socket calls; libc implements them over the network service.
TCP and UDP over IPv4 and IPv6 are offered: `AF_INET` and `AF_INET6` with
`SOCK_STREAM` and `SOCK_DGRAM`.

```text
socket()  -> Network.socket(family, type)  -> Socket channel, pages, event
connect() -> Socket.connect (answers at once), then wait on the event
send()    -> copy into the transmit ring, set kSocketTransmitted     (no message)
recv()    -> copy out of the receive ring, set kSocketConsumed       (no message)
```

**The protocol.** [network.capnp](network/network.capnp) defines `Network.socket` and
the `Socket` interface: `bind`, `connect`, `listen`, `accept`, `shutdown`, `names` and
socket options. Every call answers at once. What has to wait, a connection completing
or one arriving to accept, is reported in the shared pages and on the event, and the
C library waits for it. Failures are errno values. Addresses are always the
`Network.Address` union.

**Reaching the peer.** `connect` fails with `ENETUNREACH` when no route reaches the
destination, as `route` in [interface.h](network/interface.h) decides: no interface is
up with an address of the family, or the destination is off the link and the interface
has no gateway, for IPv4, or no advertised router and no address beyond link-local to
send from, for IPv6. lwIP alone would send such traffic through the default interface,
where it is dropped. `getsockname` on a connected datagram socket that was never bound
gives the address its route sends from, which is how Chromium tells whether IPv6
reaches beyond the link. An ICMP or ICMPv6 Destination Unreachable that quotes a SYN
not yet answered ends that connection at once: [stack.cpp](network/stack.cpp) reads
them from its raw ICMP sockets, and `connect` fails with the errno Linux gives for the
code, such as `ENETUNREACH` for no route, `EHOSTUNREACH` for an unreachable address and
`ECONNREFUSED` for an unreachable port. Like Linux, the service checks that the quoted
sequence number is one the connection sent, and leaves established connections to
their own timeouts.

**The pages.** [user-include/network/socket.h](../user-include/network/socket.h) is the
layout both sides use: a header with the ring indices, the state flags and a recorded
error, then a receive ring the service fills and a transmit ring the client fills, each
with one producer and one consumer. A stream ring holds bytes and is 1 MB, larger
than lwIP's receive window, which [socket.cpp](network/socket.cpp) reopens only as the
client consumes, so a slow reader holds the peer back rather than losing data. The
windows are scaled, 768 KB each way: a connection moves at most a window per round
trip, and the largest unscaled window, 64 KB, would hold a 4 ms Wi-Fi round trip to
130 Mb/s. A
datagram ring holds records of an address, a port and the payload, and is 128 KB, so
the largest UDP datagram always fits once it drains. A datagram arriving at a full ring
is dropped, as UDP allows.

The pages are charged to the payer of the connection the socket was made on, the program
that opened `network`, and an accepted connection's to the listener's, so a program holding
many sockets, or leaving what arrives unread, is what its page limit and the out-of-memory
killer count rather than the service
([charging a service's clients](../kernel/memory/memory.md#charging-a-services-clients)).
`useSockets` checks that bytes left unread in a loopback connection count against the suite.

The client can write every byte of the pages, so the service takes nothing it relies on
from them: it keeps the layout and the indices it advances itself and only stores the
indices there, and bounds the client's indices by the ring before they count. A client
claiming more than the ring holds gets at most a ring's worth sent, and the window
reopens by no more than was delivered. A datagram record or wrap marker that does not
fit in what the client published, or in the ring, is malformed: the service skips
everything else published so far and goes on. The client keeps no such guard against
the service.

**The event.** Both sides signal one event pair. The client sets `kSocketTransmitted`
and `kSocketConsumed` on the service's end; the service sets the readiness bits from
[readiness.h](../user-include/base/readiness.h) and two private bits,
`kSocketReceived` and `kSocketSent`, on the client's. A blocked call clears the private
bit it needs, looks at the ring once more, and only then waits for the bit, so a change
in between is never lost and a ring that is ready but too full for this caller does not
wake it repeatedly. The readiness bits are computed from the pages by
`socketReadiness`, so either side can set them: the service after a change, the client
after finding one stale, which it clears and then recomputes. Computing and setting
are two steps, so the service could set a bit from a ring the client drained or
filled in between; it keeps a sequence word in the header odd across them, and a
client clearing a bit waits out a set in progress and clears again if one overlapped.
So once a receive or send returns, the bits match the rings: `poll()` never misses a
change, and a socket it reports readable has data, the end of its stream or an error
for the next read, unless another thread read first.

**In the C library.** [library/base-cpp/sockets.cpp](../library/base-cpp/sockets.cpp)
splits a socket into a data side and a control side. The data side, the mapping and
the event, is what `send`, `recv` and the waits for a connection use after releasing the
descriptor table's lock, so a thread blocked in `recv()` leaves every other descriptor
usable, including the same socket for a thread sending on it. The control side is the
`Socket` channel, a blocking client used under the lock. The mlibc sysdeps for
`socket`, `bind`, `connect`, `listen`, `accept`/`accept4`, `sendmsg`, `recvmsg`
(which `send`, `sendto`, `recv` and `recvfrom` are built on), `shutdown`,
`getsockname`, `getpeername`, `getsockopt` and `setsockopt` call the descriptor table's
socket entries ([files.h](../user-include/base/files.h)). `read` and `write` on a
socket are `recv` and `send`. `O_NONBLOCK` comes from `SOCK_NONBLOCK`, `fcntl(F_SETFL)`
or `FIONBIO` and is shared by duplicates; `FIONREAD` reports buffered bytes, or the
next datagram's size. `MSG_PEEK`, `MSG_WAITALL`, `MSG_DONTWAIT`, `MSG_TRUNC` and
`MSG_NOSIGNAL` work; `MSG_OOB` is refused. `SO_RCVTIMEO` and `SO_SNDTIMEO` bound the
waits, and `SO_SNDTIMEO` also bounds a blocking `connect`. `fstat` reports `S_IFSOCK`.

**Options.** `SO_REUSEADDR`, `SO_KEEPALIVE`, `SO_BROADCAST` and `TCP_NODELAY` go to
lwIP, as does the traffic class, `IP_TOS` on an IPv4 socket and `IPV6_TCLASS` on an
IPv6 one. `SO_ERROR`, `SO_TYPE`, `SO_DOMAIN`, `SO_PROTOCOL` and `SO_ACCEPTCONN` are
answered from the pages. `SO_RCVBUF` and `SO_SNDBUF` report the ring sizes; setting
them is accepted and changes nothing. `SO_LINGER` can only be off.

**Closing.** The last close of a socket's descriptors closes its channel. The service
then sends what is left in the transmit ring and closes the connection, which lwIP turns
into a reset if the client left received data unread, as other systems do. A listener's
connections that were never accepted are reset. When the service itself exits, the
client's end of the event reports that its peer closed: calls on a connected socket fail
with `ECONNRESET` once the ring is empty, and other calls with `ENETDOWN`. Nothing
restores connections.

**Limitations.**

- IPv6 sockets are IPv6 only: `IPV6_V6ONLY` reads 1 and cannot be cleared, so a server
  wanting both families opens one socket for each.
- A link-local IPv6 address's scope identifier is not carried; lwIP chooses an
  interface for it.
- A UDP send that lwIP refuses, for want of a route or memory, fails after `sendto`
  has returned; the error is recorded for `SO_ERROR` only.
- ICMP errors reach only a TCP connection still being made. A datagram socket is not
  told of them, connected or not; Linux tells a connected one.
- No `SIGPIPE`: a send on a closed stream fails with `EPIPE`, as with `MSG_NOSIGNAL`.
- No raw sockets, ICMP sockets, multicast options or ancillary data. `AF_UNIX` sockets
  and `socketpair` are not the network service's; see [local sockets](local-sockets.md).
- epoll reports `EPOLLRDHUP` only with `EPOLLHUP`, when the socket can neither
  receive nor send; see [watch sets](files.md#watch-sets).

The suite's `useSockets` ([apps/testsuite/sockets.cpp](../apps/testsuite/sockets.cpp))
moves a megabyte each way over IPv4 loopback, checks a refused connection, a
nonblocking connect and accept with `poll()`, a connection served through an
edge-triggered epoll set, `FIONREAD`, `MSG_PEEK`, receive timeouts and the end of a
stream, UDP with and without `connect` including a truncated
60000-byte datagram, and an exchange over `::1`. With a network attached,
`tools/run.py` starts a TCP echo server on the host's loopback and passes its port as
`netecho=`; the suite sends it 256 KB through `10.0.2.2` and checks what comes back,
and checks that connected datagram sockets are named by the lease and, beyond the link,
by the address autoconfigured in QEMU's IPv6 prefix. Ending a connection on an ICMP
error is checked by hand: QEMU's network answers a connection its host cannot make
with one, so on a host with no IPv6 route `net connect 2001:db8::1 80` fails at once
with `EHOSTUNREACH`.

## Name resolution

Programs look names up with `getaddrinfo()`, `gethostbyname()` and `getnameinfo()`, and
the network service answers them: it knows the DNS servers as they change, and one cache
there serves every program.

```text
getaddrinfo()  -> a numeric address is converted in the C library
               -> Network.resolve(name, ipv4, ipv6)  -> addresses, canonical name
getnameinfo()  -> Network.resolveAddress(address)    -> name
```

**In the C library.** [library/base/mlibc/lookup.cpp](../library/base/mlibc/lookup.cpp)
replaces mlibc's own lookups and calls the descriptor table's resolver entries
([files.h](../user-include/base/files.h)), which [names.cpp](../library/base-cpp/names.cpp)
implements. Each lookup opens its own connection to the service on an executor of its own
on the calling thread and holds no lock, so a lookup waiting on a slow server holds back
neither another thread's lookup nor any descriptor. The C library reads no hosts file.
`gethostbyname()` asks for IPv4 addresses only, since its callers copy four bytes from each.
`getnameinfo()` writes the numeric address when there is no name, including when no
server answered, unless `NI_NAMEREQD` asks for a name. `AI_ADDRCONFIG` counts addresses
other than loopback's and IPv6 link-local ones. A machine with no such address, such as one with
no network attached, is not narrowed at all, as glibc does, so `localhost` is still
found and other names reach the resolver.

**The resolver.** [resolver.cpp](network/resolver.cpp) runs on the service's executor
over lwIP's UDP:

- **Names** are lowercased and lose one trailing dot. One without a dot is looked up in the
  [tunnels' search domains](#names-in-tunnels) first. `localhost` and the names under it are the
  loopback addresses and are never sent to a server (RFC 6761), and loopback addresses
  are named `localhost`. The [host name](#the-host-name) is not sent to one either: it is this
  machine's addresses, which are named for it.
- **Names ending in `.local`** are asked of the machines on the local network
  ([local names](#local-names)).
- **Servers** are those of the device interfaces, or a [tunnel's](#names-in-tunnels) for the
  names it answers for. They are asked in the order `configuration` lists them, two rounds over the
  list with two seconds for each reply, and a lookup gives up after ten seconds whatever
  remains. A lookup for both families asks both questions at once.
- **Queries** offer EDNS(0) with a 1232-byte payload and carry a random identifier from
  a random source port. A reply counts only if it comes from the server's address and
  port and repeats the question. A server that answers with a format error is asked
  again without EDNS; one that answers with any other failure, such as `SERVFAIL`, is
  passed over for the next.
- **Aliases** are followed through the answer, and when it ends at an alias whose
  records it does not hold, the alias is asked about in turn, eight aliases at most.
  The name they end at is the canonical name.
- **The cache** keeps each question's answer for its records' least TTL, at most an
  hour. A name that does not exist, or has no records of the type asked, is kept for the
  negative TTL its zone's SOA gives (RFC 2308), at most five minutes, or not at all when
  the reply carried no SOA. Failures are not kept. Programs asking a question already
  being asked share its query. Tunnel providers, who are asked for [outside the
  tunnels](#tunnels), share answers only among themselves. The cache is emptied when the
  servers or the tunnels' domains change and holds about a thousand answers.
- **Order.** IPv4 addresses come first, unless an interface has a global IPv6 address
  and an IPv6 router, when IPv6 comes first. That is RFC 6724's preference for native
  IPv6, without its per-address rules for scope and prefix.

**Other resolvers.** A program with a resolver of its own, rather than the C library's,
reads the servers from `/etc/resolv.conf`, which [PosixFs](files.md#settings-files)
writes from `configuration` each time it is opened: a `nameserver` line for each server
in the same order, leaving out any on a port other than 53, since resolv.conf cannot
name one, and a `search` line when there are search domains those servers are asked
about. Such a program bypasses the service's cache and its answers for `localhost`;
`/etc/hosts` gives it those.

Failures reach the C library as `getaddrinfo()` reports them:

| `Network.resolve` | `getaddrinfo()` | When |
|---|---|---|
| `kNotFound` | `EAI_NONAME` | The name does not exist, or has no address of the families asked |
| `kInvalid` | `EAI_NONAME` | It cannot be a DNS name: an empty or over-long label, or a space |
| `kNotReady` | `EAI_AGAIN` | There is no DNS server to ask about the name |
| `kTimedOut` | `EAI_AGAIN` | No server answered |
| `kUnexpected` | `EAI_AGAIN` | Every server that answered failed |
| `kNoMemory` | `EAI_MEMORY` | 256 questions are already being asked |
| `kAccessDenied` | `EAI_FAIL` | The program may not ask about the name; see [Reach](#reach) |

**Limitations.**

- No TCP: a truncated reply is used as far as it goes, and one holding no answers counts
  as the server failing.
- No DNSSEC validation. Answers are trusted as the configured server gives them; the
  random identifier and port are the only defense against forged replies.
- Only tunnels have search domains: DHCP's domain options are not read.
- The C library reads no hosts file. `getaddrinfo()` takes a service name such as
  `"http"` from `/etc/services`, which lists only common ones
  ([settings files](files.md#settings-files)). `gethostbyaddr()` and `gethostbyname2()`
  are mlibc's, which return nothing.

The suite's `useNameResolution` ([apps/testsuite/names.cpp](../apps/testsuite/names.cpp))
checks localhost both ways, `gethostbyname()` and a malformed name. With a network
attached, `tools/run.py` serves a fixture zone under `.test` on the host's loopback over
UDP and passes its port as `netdns=`; the suite names `10.0.2.2` and that port as the
interface's DNS server, then checks each family, aliases with and without their target's
records, a name with only IPv4, one that does not exist, a failing server, an answer
larger than 512 bytes, that a TTL is honored and a zero one is not, and reverse lookups of
both families. Lookups through QEMU's own forwarder at `10.0.2.3` depend on the host's
connection to the internet, so they are a manual check.

## The host name

`hostname` in the `system.network` settings ([settings.json](network/settings.json)) names the
machine, `desktop` by default. It is one DNS label, at most 63 letters, digits and hyphens with
neither first nor last a hyphen, which the settings' `hostname`
[format](../library/settings.md#value-model) checks, so Settings refuses anything else, whether it
is typed as Host name at the top of the Network page or given to
`Settings set system.network.hostname laptop`. Case is kept as written.

- **Programs.** `gethostname()` and `uname()`'s `nodename` give it. The
  [Time service](time.md#the-systems-zone) publishes it on the page it publishes the system's zone
  and locale on, which every program's C library maps, so a change reaches running programs without
  a message. While the page cannot be had, as in a program without libbase-cpp, the C library gives
  `desktop`. Ported programs that read `/etc/hostname` find it there
  ([settings files](files.md#settings-files)). Go's `os.Hostname()` calls `uname()`, so Go programs
  see it too. `sethostname()` fails with `ENOSYS`: the name is changed through the setting.
- **DHCP.** Each interface's DHCP client sends it as option 12, which a home router lists the
  machine by and may register in its own DNS. A change renews each lease the interfaces hold, so
  the server hears it at once rather than at the next renewal.
- **Tailscale** tells the tailnet the name as its daemon starts, and the tailnet names the device
  after it unless `tailscale up --hostname` chose another name or the tailnet's administrator renamed
  the device. A daemon already running keeps the name it started with; turning Tailscale off and on
  again on Settings' [VPN page](../apps/settings/README.md#vpn) starts it anew.
- **Lookups.** The [resolver](#name-resolution) answers for the name itself, as it does for
  `localhost`, so it is never sent to a DNS server, whatever the asker may reach: `getaddrinfo()`
  finds this machine's addresses, with the name as it is set as the canonical name, and
  `getnameinfo()` names any of them for it. They are the addresses of every interface that is up
  with its link up, tunnels' included, the default interface's first, IPv4 before IPv6 unless IPv6
  is [preferred](#name-resolution). Loopback addresses stay `localhost`'s, and IPv6 link-local
  ones, which mean nothing without their interface, and IPv6 ones no longer or not yet preferred are
  left out. A machine with none of the families asked for answers with loopback's, so a program
  can always find its own machine by name, much as systemd's `nss-myhostname` does on Linux. The
  name under a domain, as a router's DNS may know it, is asked of servers as any other name is.
- **The local network** finds the machine by the name followed by `.local`
  ([local names](#local-names)).

The suite's `useHostName` ([apps/testsuite/hostname.cpp](../apps/testsuite/hostname.cpp)) checks
the default, that a change reaches `gethostname()`, `uname()` and `/etc/hostname`, that the
settings refuse names that are not one label, and that lookups of the name in either case find
only this machine's addresses and the reverse lookup of its IPv4 address the name. QEMU's DHCP
server shows nothing of option 12; a router's list of clients is the check for that.

## Local names

Machines on a network find each other by name with no server, through multicast DNS (RFC 6762), and
find what each other offers through service discovery over it (RFC 6763), as macOS, Windows, Linux with
Avahi, printers and a NAS do. The network service does both for every program, so none has to
take port 5353 or join a group. This machine is `desktop.local` to the others: the
[host name](#the-host-name) followed by `.local`.

[localnames.cpp](network/localnames.cpp) is the protocol, free of lwIP and of the clock;
[multicast.cpp](network/multicast.cpp) gives it the messages, the interfaces' addresses and the time;
and [messages.cpp](network/messages.cpp) reads and writes the messages, which the
[resolver](#name-resolution) shares.

- **Links.** It works over IPv4 and IPv6 on every device interface that is up, and on no
  [tunnel](#tunnels). What was sent to this machine alone counts only from an address on the link,
  and the port is the service's: a program that binds it gets `EADDRINUSE`.
- **This machine's name** is asked for three times, a quarter of a second apart, before it is used, and
  announced once nobody has answered. When another machine has it, this one becomes `desktop-2.local`,
  then `desktop-3.local`, and says so in the log. The name set in the settings stays as it is.
  `configuration` gives the name in use as `localName`, which `net` prints and Settings shows on its
  Remote Login page. The name is claimed afresh when a link comes up, and taken
  back when the setting `announce` in `system.network` is turned off. Off, this machine answers nothing
  and still finds others. No name is used before the user volume is there, as while the computer
  [asks for its password at boot](lock.md#unlocking-at-boot), since the settings on it name the machine
  and say whether to announce it.
- **Looking a name up.** `getaddrinfo()` and all that goes through the [resolver](#name-resolution)
  find `nas.local`. The machines on the links are asked first, and again after a second, and have
  three seconds before the name is taken not to exist. A machine that answers has 100 ms more to
  give the rest of its addresses. IPv6 link-local addresses are left out, since the
  [socket protocol](#sockets) names no interface. Answers are kept for as long as their records allow,
  at most 75 minutes.
- **DNS servers** are asked about a `.local` name too, for a program that may
  [ask them](#reach), once the links have had a quarter of a second: some routers and company networks
  give such names themselves. The first to know the name answers. A name in a
  [tunnel's domains](#names-in-tunnels) is asked of the tunnel alone.
- **Finding services.** `Network.services` answers the services of a type, such as `_smb._tcp`, that
  other machines announce, each with the name a person knows it by, its machine's name and its port,
  and waits for a change. The links are asked when a program first wants a type, and then at intervals
  that grow from a second to a minute, for as long as a program that wants it stays connected.
  SmbFs finds servers this way ([servers](smb.md#finding-servers)).
- **Announcing one.** `Network.announce` announces a service at a port of this machine, under its
  name, until the program's connection closes. SshServer announces
  [remote login](ssh.md#who-may-connect).

Both calls need `network:local`, as looking up a `.local` name does ([reach](#reach)). What is found is
whatever machines on the network say: a name is no proof of who answers to it, which is for
the protocol above to establish, as SSH's host keys and SMB's signing do.

**Limitations.**

- `getnameinfo()` does not find another machine's `.local` name from its address: it asks DNS servers
  alone.
- Services' TXT records are not read, and an announced service's is empty.
- Nothing is relayed between links or into a tunnel, and Linux's
  [virtual network](vms.md#the-network) is not a link: Linux finds `.local` names through the resolver
  here, and its own services are not announced.

### Testing local names

The host test ([localnames_test.cpp](network/localnames_test.cpp)) puts several machines on a link
whose clock it moves, and checks claiming a name and losing it to another, answers, lookups, services
coming and going, the messages, and that malformed ones are refused.

QEMU's user network has nobody else on it. `tools/run.py` puts another machine on the guest's link
through QEMU's network filters ([neighbor.py](../tools/neighbor.py)): it answers for
`neighbor.local` and announces the SMB fixture's server, and asks about the guest's names when the
suite has it do so. `useLocalNames` ([names.cpp](../apps/testsuite/names.cpp)) checks that each finds
the other's name and services, and that a service goes with the program that announced it. `useSmb`
connects to the server by the name found, and `useNetworkReach` checks who may look.

## Reach

What a program reaches through the service depends on the scopes its connection carries, which
its manifest declares ([declared use](../library/loader.md#declared-use)):

| Destination | Needs |
|---|---|
| This machine: loopback, the unspecified address and every interface's own addresses | `network`, and the other end in the same sandbox, or a listener with `network:guests` and `network:local` |
| The local network, and the networks a tunnel has specific routes for | `network:local` |
| Anywhere else: the internet | `network:internet`, or `network:internet/<host>` for [one host](#hosts) |

`network` with no scope reaches only this machine, and reads the configuration, counters and time,
which is all PosixFs and Stats need. Three more scopes are not about destinations: `network:tunnel` lets a
program [provide a tunnel](#tunnels), `network:providers` see how the [providers](#providers) are
doing, and `network:guests` take connections from other sandboxes, as below. Full access carries `network:local` and `network:internet`
([bounded launches](../library/loader.md#bounded-launches)), so a program without a manifest
started from a terminal with full access reaches everything, as it would on another system.

- **What is local.** RFC 1918's ranges, link-local (`169.254.0.0/16`, `fe80::/10`), shared address
  space (`100.64.0.0/10`), `0.0.0.0/8`, unique local (`fc00::/7`), site-local (`fec0::/10`, which
  QEMU's user network advertises), multicast and broadcast, and every prefix an interface is on:
  each IPv4 subnet, each IPv6 address's `/64` and the prefixes routers advertise as on-link, so a
  printer with a global IPv6 address is local. An IPv4-mapped address, and one translated by NAT64
  (`64:ff9b::/96`), leads where its IPv4 address does. [reach.cpp](network/reach.cpp) classifies
  addresses, as the interfaces are when it is asked.
- **Through a tunnel.** What a [tunnel](#tunnels) carries by a route for particular networks is local
  too, whatever its address, since it is a network this machine has joined. What it carries by a route
  shorter than `/8`, or `/16` for IPv6, is judged by its address alone, so the internet through an exit
  node is still the internet. The tunnel's route counts only for traffic that goes through the tunnel:
  not for a socket bound to another interface's address, nor for a provider's own sockets, nor for a
  packet that arrived on another interface.
- **Addresses, not names.** The address is checked when a stream connects or a connection is
  accepted, when a datagram socket connects, for each datagram sent or received, and for `echo`, so
  a public name that resolves to `192.168.1.1` gains nothing.
- **Lookups.** A question carries its name to whoever answers for the name's zone, so `resolve` and
  `resolveAddress` ask DNS servers about any name only for a program with `network:internet`. One
  given [hosts](#hosts) may ask about those, and not for the name of an address. One with
  `network:local` may ask about the names in a [tunnel's domains](#names-in-tunnels), whose networks it
  reaches, but not about the rest when a tunnel answers for every name, and has the machines on the
  local network asked about names ending in `.local`, which reach no server. Otherwise they fail with
  `kAccessDenied`. Numeric addresses, `localhost` and loopback addresses need no server and
  are answered for any program.
- **Exposure.** Binding to a port other than zero at an address other than loopback
  (`127.0.0.0/8` and `::1`), and listening anywhere but loopback, need `network:local`. Binding to
  port zero is allowed anywhere, since sending from an unbound socket does the same.
- **Loopback stays within a sandbox.** A sandbox is the private `/tmp` a program sees
  ([private /tmp](files.md#private-tmp)), which the Loader names in `Provider.connect`;
  programs that see the shared `/tmp`, those with full access among them, are one sandbox. A
  connection to a listener in another sandbox fails with `ECONNREFUSED`, as if nothing listened,
  and accepting checks again by finding the connecting socket. A listener whose program has
  `network:guests`, which only the system's manifests grant, takes connections from other sandboxes
  as a computer on the local network would: from programs that have `network:local`. VmWorker
  has it, for [Linux's servers](vms.md#servers-in-linux). Datagrams stay
  within a sandbox whatever the scopes. A datagram to or from a socket in
  another sandbox is dropped, as is one whose sender has gone, since where it came from can no
  longer be told; the service delivers datagrams to this machine as they are sent, so a sender
  that closes its socket straight after is still there. The service's own sockets, the
  resolver's and the clock's, belong to no sandbox and take only replies.
- **Refusals.** `connect`, `bind` and `listen` fail with `EACCES`, or `ECONNREFUSED` for a
  listener in another sandbox that may not be reached, and `echo` with `kAccessDenied`. A datagram `sendto` addresses
  where the socket may not send is dropped after the call has returned, with `EACCES` recorded for
  `SO_ERROR`, since sending does not wait for the service. Each socket logs its first refusal of
  each kind, naming the program and the scope it lacks.

**Limitations.**

- An established connection is not checked again when the interfaces change, as when an address
  that was on the internet becomes on-link; datagrams are.
- A program with `network:local` and not `network:internet` can look up a machine on the local network
  only by its `.local` name, and not by one the router's DNS gives it.
- A tunnel's domains are its provider's word. One that lists a public domain answers for it, and lets
  programs with only `network:local` ask its servers about names there.
- A tunnel whose provider gives it the internet in pieces, each a specific route, makes the internet
  local to every program while it lasts.

### Hosts

`network:internet/<host>` gives a program one host of the internet, and a program may have any number
of them. `<host>` ([hosts.h](../user-include/network/hosts.h)) is in lower case without a last dot,
and is one of

- a name of two labels or more, which stands for itself alone;
- `*.` and such a name, which stands for every name under it and not for the name itself;
- an IPv4 address.

Such a program may look up the names it was given, and connect and send to the addresses its own
lookups found for them and to the IPv4 addresses it was given. The service keeps what they found for
each running program, across its connections and until an hour after the last one opened once none is
left, and forgets the oldest past 4096 addresses. A program that resolves names some other way, as by
asking a DNS server itself, reaches neither the server nor the addresses.

A host whose address is on the local network needs `network:local` as well. `network:internet` covers
every host, as a scope covers the narrower ones below it, and full access has it.

**Limitations.** The service sees addresses and not what is asked of them, so a program given one host
also reaches every other host at the same address, as many behind a content delivery network are.
There is no form for an IPv6 address, a port or a range of addresses.

### Testing reach

The host test ([reach_test.cpp](network/reach_test.cpp)) checks the classification and the hosts. The
suite's `useNetworkReach` ([apps/testsuite/reach.cpp](../apps/testsuite/reach.cpp)) starts copies of
AccessProbe restricted to `network`, `network:local`, `network:internet` or one host, and checks
connecting to the local network and the internet, listening, datagrams, lookups, and loopback within and
across sandboxes, to a listener with `network:guests` among them. None of it needs a network
attached.

## The clock

The kernel's real-time clock starts from the machine's battery-backed clock at boot (the
CMOS clock on the PC, the PL031 on the virt board), and the network service sets it from
SNTP servers (RFC 4330) once the network is up, then hourly.

- **The kernel.** `clockSet` in [time.h](../common-include/base/system/time.h) replaces the
  offset the real-time clock adds to the monotonic one, so timers, which all run on the
  monotonic clock, are unaffected. It needs the `clock` manifest right
  (`SystemRights::kSetClock`), which only the network service and the suite's test service
  hold. The battery-backed clock is not written, so each boot starts from it again. The C
  library's `clock_settime` and `settimeofday` call it for `CLOCK_REALTIME` and fail with
  `EPERM` in a program without the right.
- **The client.** [clock.cpp](network/clock.cpp) sends a version 4 client request whose
  transmit timestamp is random rather than the time (RFC 9109's suggestion, so a forged reply
  has to echo it), and accepts the first reply from that address and port that echoes it.
  It rejects a server that says it is unsynchronized, a refusal (stratum 0) and stratum past
  15. The offset is the usual `((T2 - T1) + (T3 - T4)) / 2`, with the arrival measured on the
  monotonic clock. Offsets under a millisecond are recorded but not applied; anything larger
  steps the clock at once. There is no slewing and no filtering over several samples.
- **Servers.** `servers` in the `system.time` settings lists them in order, each a host name
  or address with an optional port; the default is `pool.ntp.org`. Names go through the
  service's own [resolver](#name-resolution), and up to four of a name's addresses are asked,
  two seconds each, before the next server. `synchronize` turns the automatic rounds off.
  Servers that DHCP's option 42 names are not used. The domain's `zone` is the
  [Time service's](time.md).
- **When.** A round starts when the network first has somewhere to send (an IPv4 address or
  a global IPv6 address on the default interface), when the settings change, and when a
  program calls `Network.synchronize`, which waits for a round started after the request.
  After a success the next is an hour later; a failed round is retried after 64 seconds,
  doubling up to an hour, and sooner when the network changes while the clock was never
  set. `Network.time` reports the servers, whether the clock has been set and the exchange
  that last set it.

The suite's `useClock` ([apps/testsuite/clock.cpp](../apps/testsuite/clock.cpp)) checks that
a program without the right cannot set the clock. With a network attached, `tools/run.py`
serves SNTP on the host's loopback (`ntp_reply`), one server with the host's time
(`netntp=`) and one refusing every request (`netntprefuse=`). The suite names the refusing
server alone and expects the round to fail, then both and expects the clock set from the
second; then the test service moves the clock back a day, and the next round must set it
forward by that day to within five seconds of the time measured on the monotonic clock.

## Library choices

| Need | Chosen | Why | Alternatives set aside |
|---|---|---|---|
| TCP/IP | [lwIP](https://savannah.nongnu.org/projects/lwip/) 2.2, submodule in `external/lwip` | C, BSD licensed, IPv4 and IPv6, TCP, UDP, DHCP, SLAAC, ARP/ND and loopback. Its raw (callback) API runs on one thread with no OS layer (`NO_SYS=1`), which matches a service executor. | smoltcp and Fuchsia's Netstack3 need a Rust toolchain; gVisor netstack needs Go; LKL and rump kernels bring a foreign kernel's threading and memory model; picoTCP is GPL and unmaintained. |
| TLS and crypto | OpenSSL 4.1, submodule in `external/openssl` ([port](../ports/openssl/README.md)) | CPython's `ssl` and `hashlib` support only OpenSSL-compatible libraries, and OpenSSH and curl build against it. One library serves all three. | mbedTLS and wolfSSL do not serve Python's `ssl`. BoringSSL has no stable API and CPython does not support it; Chromium brings its own copy regardless (see [Chromium](https://github.com/desktopos/DesktopOS-Ports/blob/master/chromium/README.md)). |
| HTTP | libcurl and the `curl` tool ([port](../ports/curl/README.md)) | The expected client, and a library other ports link. | |
| SSH | OpenSSH portable ([port](../ports/openssh/README.md)) | `ssh`, `scp`, `sftp`, `ssh-keygen` behave as users expect, and its server code is behind the [SSH server](ssh.md). | Dropbear is smaller but its client differs from OpenSSH in configuration and agent behavior. |
| Name resolution | The network service's own resolver | The service already knows the DNS servers as DHCP and the settings change them, one cache serves every program, and a lookup is one call rather than a socket's setup. | mlibc's resolver reads one IPv4 server from `/etc/resolv.conf`, asks only for A records when either family will do, uses a fixed query identifier and parses replies without bounds checks. lwIP's resolver returns one address per lookup from a single global server list. c-ares would still need the server list from the service, and a cache of its own in every program. |
| Local names | The network service's own, for asking and answering both | One cache and one owner of the port for every program, driven by the service's own timers and tested on a simulated link. | lwIP's responder keeps no cache of what others say and renames nothing on a conflict without the application's help. Avahi is LGPL and is reached over D-Bus. Apple's mDNSResponder brings a daemon, sockets and an interface of its own. |
| Compression | zlib ([port](../ports/zlib/README.md)) | curl, OpenSSH and Python's `zlib`. | |
| Trust store | Mozilla's CA bundle as distributed by curl | One PEM file in the system volume that OpenSSL is configured to read, `/Desktop/Data/ssl/cert.pem`. | |

lwIP's known limits are throughput (it sends selective acknowledgements but
retransmits without the peer's, and runs on one thread) and a simple routing
model (subnet match, then the default interface), which the service extends
through its hooks ([Routing](#routing)). Keeping it behind the network
service and our own socket protocol means it can be replaced without touching
drivers or applications if measurements call for it. Its own sockets layer
(`LWIP_SOCKET`) is not used: sockets are implemented in the client's libc over
our protocol.

## Wi-Fi

[Wi-Fi](../drivers/wireless.md) reaches the network service as one more `ethernet`
device. What lets it do so:

- **Data and control are separate interfaces.** A Wi-Fi driver implements
  `ethernet` for data and hands out its `Wireless` control half, for scanning,
  joining and link status, from `Ethernet.wireless`. The network service never calls
  it and never learns about 802.11; the WPA2 handshake runs in the driver's 802.11
  layer.
- **Link state is more than up and down.** `linkState` reports a medium-neutral
  state (down, connecting, up) and a link identity that changes on roaming, so the
  service restarts DHCP and router discovery when the network behind an interface
  may have changed, not only when the link drops.
- **Several interfaces at once.** Interfaces are found dynamically and keyed by
  MAC, configuration is per interface, and wired is preferred to wireless (see
  [Routing](#routing)).
- **Addresses come and go.** Sockets bound to an address that disappears fail
  rather than hang, and DNS servers are queried per lookup rather than written
  into a file.
- **Headroom and MTU are reported, not assumed.** Wi-Fi drivers often need
  headroom for their own headers; `info` carries it from the first driver.

## Later

- Offloads: checksum first (virtio-net and the Realtek both offer it; lwIP can
  disable software checksums per interface), then segmentation.
- Policy finer than [hosts](#hosts), by port, if something needs it.
- ICMP sockets for `ping` without raw-socket authority, as Linux's ping sockets do.
- Throughput measurement against a host fixture, with `--trace`, before
  committing to the ring transport for driver frames or replacing lwIP.
