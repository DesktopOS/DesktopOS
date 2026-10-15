# Networking

This is a proposal for the path from a virtio network device in QEMU to DNS,
HTTP(S) and SSH on the laptop's wired Ethernet, and the decisions that keep Wi-Fi a
later addition rather than a redesign. Phases 1 through 5 are implemented: the `ethernet`
device class and its drivers, including the laptop's wired Ethernet, described in
[Ethernet devices](../drivers/ethernet.md), the network service, described in [The network service](#the-network-service), BSD
sockets over it, described in [Sockets](#sockets), and host name lookups, described in
[Name resolution](#name-resolution). Phase 6 is too: setting the clock, described in
[The clock](#the-clock), [OpenSSL](../ports/openssl/README.md) with its trust store,
[curl](../ports/curl/README.md), and Python's network, TLS and compression modules,
and phase 7, the [OpenSSH](../ports/openssh/README.md) client. Everything else here is
proposed.

## Shape

```text
applications (curl, ssh, python)
  libc sockets, getaddrinfo, poll      library/base-cpp + mlibc sysdeps
        | Network / Socket channels (control, Cap'n Proto)
        | per-socket shared rings + readiness event (data)
        v
network service                        lwIP, one executor thread
  interfaces, routing, DHCP, SLAAC, ARP/ND, loopback, DNS resolver, SNTP client
        | Ethernet channel per device (control, Cap'n Proto)
        | driver-owned shared frame pools (data)
        v
drivers: wired Ethernet and Wi-Fi, both through the ethernet class
```

Three boundaries carry the design:

1. **The `ethernet` device class.** A driver moves Ethernet II frames and reports
   link state. It knows nothing about IP. A Wi-Fi driver implements the same
   class for its data path, since 802.11 data is presented to a host stack as
   Ethernet frames on every mainstream system.
2. **The network service.** One process owns every interface, the TCP/IP stack,
   address configuration and the socket table. Holding a `Network` channel is
   the authority to use the network.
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
  sending never waits on the driver; a frame with no buffer to hand is dropped.
  A withdrawn device's netif is removed. A loopback interface always exists.
- **Addressing.** Each interface uses DHCPv4 unless the `system.network` settings
  ([settings.json](network/settings.json)) say otherwise. Entries under
  `interfaces` are keyed by hardware address, such as
  `[interfaces."52:54:00:12:34:56"]`, and can disable an interface, which leaves
  its device for other programs, give it a static address, prefix length and
  gateway, or name DNS servers in place of DHCP's, IPv4 or IPv6 and each with an
  optional port, such as `192.0.2.53:5353` or `[2001:db8::53]:5353`. Changes apply
  while the service runs. Address conflict detection is off, since it delays every lease
  by seconds.
- **IPv6.** Each interface takes a link-local address from its hardware address
  and autoconfigures addresses in the prefixes routers advertise (SLAAC), after
  duplicate address detection. There is no DHCPv6. DNS servers that router
  advertisements name in RDNSS options (RFC 8106) are recorded per interface, at
  most three, until their lifetime ends or the link goes down. The service reads
  them from advertisements itself, since lwIP's RDNSS support only feeds its own
  resolver.
- **Routing.** lwIP routes IPv4 to each interface's subnet, then through one
  default interface. The service chooses it among interfaces whose link is up and
  that have an address: one with a gateway before one without, then a wired one
  before a wireless one (by the device's `medium`), then the first. When two
  interfaces share the destination's subnet, as a laptop's cable and radio on one
  home network do, `LWIP_HOOK_IP4_ROUTE_SRC` picks the wired one for traffic from
  no particular address; traffic from an address leaves through that address's
  interface. IPv6 goes to
  addresses' and advertised on-link prefixes, then to a router advertised on the
  interface the same preference chooses among those with a router and an address
  beyond link-local, through lwIP's `LWIP_HOOK_IP6_ROUTE`; a packet whose source
  address is set leaves through that address's interface. So a laptop on a cable
  sends through it while its radio stays joined, and moves to the radio when the
  cable's link goes down. `configuration` lists the IPv4 default route and the IPv6
  routers of the chosen interface only, since only those carry traffic.
- **DNS servers.** Recorded per interface from DHCP's option 6 through lwIP's
  option hook and from router advertisements, DHCP's first, or taken from the
  settings in place of both. DHCP's apply while a lease is held, and are taken
  from each reply, so a renewal or a reconnect that keeps the address updates
  them too. An interface keeps its lease while its link is down, but its servers
  are left out until the link is back. `configuration` lists them, each with
  its port, with the default interface's first, and the service's own
  [resolver](#name-resolution) asks them in that order; lwIP's resolver is not
  built.
- **`configuration(since)`** reports interfaces, addresses and their origin,
  routes and DNS servers, and waits for a change with the generation pattern. The C
  library's `getifaddrs()` ([ifaddrs.cpp](../library/base/mlibc/ifaddrs.cpp)) reports
  each interface's addresses from it.
  **`echo`** sends an ICMP or ICMPv6 echo request from the service and waits for
  the reply; a link-local IPv6 destination is refused, since an address in the
  schema names no interface. **`counters`** reports per-interface traffic and
  lwIP's protocol counters, which the [Stats service](stats.md#network) relays to
  `sysctl net.*`.
- **`net`** ([apps/network/net.cpp](../apps/network/net.cpp)) prints the
  configuration, `net ping HOST` sends echoes through the service,
  `net lookup HOST` shows what the resolver answers for a name or an address,
  `net time` shows the time servers and the exchange that last set the clock (`net time sync`
  asks them now), and `net connect HOST PORT` is a TCP client over the C library's sockets: it sends
  standard input, prints what comes back, half-closes at the end of input and
  exits when the other end closes. zsh cannot pipe a builtin into it, so input
  comes from an external command, such as `toybox printf`. `net wifi` shows and
  changes what the [wireless service](../drivers/wireless.md#the-wireless-service)
  joins.

The suite's `useNetwork` checks the lease of 10.0.2.15/24 from QEMU's DHCP
server, the default route through 10.0.2.2, the DNS server 10.0.2.3, link-local
and autoconfigured `fec0::/64` addresses, the DNS server `fec0::3` QEMU's router
advertisements name, loopback, echoes over loopback and to
10.0.2.2 and `fec0::2`, and a switch to static addressing with a DNS override and
back. `useNetworkUtilities` runs `net`, `net ping`, `net lookup`, `net connect` (refused on
loopback, and through the host echo server when a network is attached) and `sysctl net.*`. `useEthernet` disables its interface in these settings to
test the driver directly; see [Ethernet devices](../drivers/ethernet.md#testing).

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

**The pages.** [user-include/network/socket.h](../user-include/network/socket.h) is the
layout both sides use: a header with the ring indices, the state flags and a recorded
error, then a receive ring the service fills and a transmit ring the client fills, each
with one producer and one consumer. A stream ring holds bytes and is 1 MiB, larger
than lwIP's receive window, which [socket.cpp](network/socket.cpp) reopens only as the
client consumes, so a slow reader holds the peer back rather than losing data. The
windows are scaled, 768 KiB each way: a connection moves at most a window per round
trip, and the largest unscaled window, 64 KiB, would hold a 4 ms Wi-Fi round trip to
130 Mb/s. A
datagram ring holds records of an address, a port and the payload, and is 128 KiB, so
the largest UDP datagram always fits once it drains. A datagram arriving at a full ring
is dropped, as UDP allows.

**The event.** Both sides signal one event pair. The client sets `kSocketTransmitted`
and `kSocketConsumed` on the service's end; the service sets the readiness bits from
[readiness.h](../user-include/base/readiness.h) and two private bits,
`kSocketReceived` and `kSocketSent`, on the client's. A blocked call clears the private
bit it needs, looks at the ring once more, and only then waits for the bit, so a change
in between is never lost and a ring that is ready but too full for this caller does not
wake it repeatedly. The readiness bits are computed from the pages by
`socketReadiness`, so either side can set them: the service after a change, the client
after finding one stale, which it clears and then recomputes. `poll()` can report
readiness that an operation then finds gone, as on other systems, but never misses one.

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
- No `SIGPIPE`: a send on a closed stream fails with `EPIPE`, as with `MSG_NOSIGNAL`.
- No raw sockets, ICMP sockets, Unix-domain sockets, `socketpair`, multicast options or
  ancillary data.
- epoll reports `EPOLLRDHUP` only with `EPOLLHUP`, when the socket can neither
  receive nor send; see [watch sets](files.md#watch-sets).

The suite's `useSockets` ([apps/testsuite/sockets.cpp](../apps/testsuite/sockets.cpp))
moves a megabyte each way over IPv4 loopback, checks a refused connection, a
nonblocking connect and accept with `poll()`, a connection served through an
edge-triggered epoll set, `FIONREAD`, `MSG_PEEK`, receive timeouts and the end of a
stream, UDP with and without `connect` including a truncated
60000-byte datagram, and an exchange over `::1`. With a network attached,
`tools/run.py` starts a TCP echo server on the host's loopback and passes its port as
`netecho=`; the suite sends it 256 KiB through `10.0.2.2` and checks what comes back.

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
neither another thread's lookup nor any descriptor. There is no hosts file. `gethostbyname()`
asks for IPv4 addresses only, since its callers copy four bytes from each.
`getnameinfo()` writes the numeric address when there is no name, including when no
server answered, unless `NI_NAMEREQD` asks for a name. `AI_ADDRCONFIG` counts addresses
other than loopback's and IPv6 link-local ones.

**The resolver.** [resolver.cpp](network/resolver.cpp) runs on the service's executor
over lwIP's UDP:

- **Names** are lowercased and lose one trailing dot. There are no search domains, so a
  single-label name is asked about as it is. `localhost` and the names under it are the
  loopback addresses and are never sent to a server (RFC 6761), and loopback addresses
  are named `localhost`.
- **Servers** are asked in the order `configuration` lists them, two rounds over the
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
  being asked share its query. The cache is emptied when the list of servers changes and
  holds about a thousand answers.
- **Order.** IPv4 addresses come first, unless an interface has a global IPv6 address
  and an IPv6 router, when IPv6 comes first. That is RFC 6724's preference for native
  IPv6, without its per-address rules for scope and prefix.

Failures reach the C library as `getaddrinfo()` reports them:

| `Network.resolve` | `getaddrinfo()` | When |
|---|---|---|
| `kNotFound` | `EAI_NONAME` | The name does not exist, or has no address of the families asked |
| `kInvalid` | `EAI_NONAME` | It cannot be a DNS name: an empty or over-long label, or a space |
| `kNotReady` | `EAI_AGAIN` | No interface has a DNS server |
| `kTimedOut` | `EAI_AGAIN` | No server answered |
| `kUnexpected` | `EAI_AGAIN` | Every server that answered failed |
| `kNoMemory` | `EAI_MEMORY` | 256 questions are already being asked |

**Limitations.**

- No TCP: a truncated reply is used as far as it goes, and one holding no answers counts
  as the server failing.
- No DNSSEC validation. Answers are trusted as the configured server gives them; the
  random identifier and port are the only defense against forged replies.
- No search domains: DHCP's domain options are not read.
- No hosts file, and no services file, so `getaddrinfo()` with a service name such as
  `"http"` fails with `EAI_SERVICE`; numeric ports work. `gethostbyaddr()` and
  `gethostbyname2()` are mlibc's, which return nothing.

The suite's `useNameResolution` ([apps/testsuite/names.cpp](../apps/testsuite/names.cpp))
checks localhost both ways, `gethostbyname()` and a malformed name. With a network
attached, `tools/run.py` serves a fixture zone under `.test` on the host's loopback over
UDP and passes its port as `netdns=`; the suite names `10.0.2.2` and that port as the
interface's DNS server, then checks each family, aliases with and without their target's
records, a name with only IPv4, one that does not exist, a failing server, an answer
larger than 512 bytes, that a TTL is honored and a zero one is not, and reverse lookups of
both families. Lookups through QEMU's own forwarder at `10.0.2.3` depend on the host's
connection to the internet, so they are a manual check.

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

| Need | Proposed | Why | Alternatives set aside |
|---|---|---|---|
| TCP/IP | [lwIP](https://savannah.nongnu.org/projects/lwip/) 2.2, submodule in `external/lwip` (in use) | C, BSD licensed, IPv4 and IPv6, TCP, UDP, DHCP, SLAAC, ARP/ND and loopback. Its raw (callback) API runs on one thread with no OS layer (`NO_SYS=1`), which matches a service executor. | smoltcp and Fuchsia's Netstack3 need a Rust toolchain; gVisor netstack needs Go; LKL and rump kernels bring a foreign kernel's threading and memory model; picoTCP is GPL and unmaintained. |
| TLS and crypto | OpenSSL 3.5, submodule in `external/openssl` (in use; [port](../ports/openssl/README.md)) | CPython's `ssl` and `hashlib` support only OpenSSL-compatible libraries, and OpenSSH and curl build against it. One library serves all three. | mbedTLS and wolfSSL do not serve Python's `ssl`. BoringSSL has no stable API and CPython does not support it; Chromium brings its own copy regardless (see [Electron](../ports/electron/README.md)). |
| HTTP | libcurl and the `curl` tool (in use; [port](../ports/curl/README.md)) | The expected client, and a library other ports link. | |
| SSH | OpenSSH portable, the client (in use; [port](../ports/openssh/README.md)) | `ssh`, `scp`, `sftp`, `ssh-keygen` behave as users expect, and `sshd` can follow. | Dropbear is smaller but its client differs from OpenSSH in configuration and agent behavior. |
| Name resolution | The network service's own resolver (in use) | The service already knows the DNS servers as DHCP and the settings change them, one cache serves every program, and a lookup is one call rather than a socket's setup. | mlibc's resolver reads one IPv4 server from `/etc/resolv.conf`, asks only for A records when either family will do, uses a fixed query identifier and parses replies without bounds checks. lwIP's resolver returns one address per lookup from a single global server list. c-ares would still need the server list from the service, and a cache of its own in every program. |
| Compression | zlib (in use; [port](../ports/zlib/README.md)) | curl, OpenSSH and Python's `zlib`. | |
| Trust store | Mozilla's CA bundle as distributed by curl (in use) | One PEM file in the system volume that OpenSSL is configured to read, `/Desktop/Data/ssl/cert.pem`. | |

lwIP's known limits are throughput (it sends selective acknowledgements but
retransmits without the peer's, and runs on one thread) and a simple routing
model (subnet match, then the default interface). Keeping it behind the network
service and our own socket protocol means it can be replaced without touching
drivers or applications if measurements call for it. Its own sockets layer
(`LWIP_SOCKET`) is not used: sockets are implemented in the client's libc over
our protocol.

## Phases

Each phase ends with something `tools/run.py test <arch> --headless` exercises on
both architectures, unless noted.

### 1. The `ethernet` device class and VirtioNet (implemented)

[Ethernet devices](../drivers/ethernet.md) describes the contract and VirtioNet.
The decisions later phases build on:

- One connection at a time owns the frame path, and the network service is that
  connection for every enabled interface. Other connections can read the
  description and follow the link.
- Frames stay in a driver-owned pool shared with the client; RPC carries batches
  of buffer numbers, offsets and lengths. Received buffers are the client's until
  released, so the service can wrap them in pbufs and read them in place. If
  measurement shows the batch RPC dominates, the same pool can move to shared
  descriptor rings with Event doorbells without changing ownership.
- `info` reports headroom, MTU and medium from the first driver, and `linkState`
  reports an identity as well as up and down; see [Keeping Wi-Fi open](#keeping-wi-fi-open).
- The QEMU virtio device sets attach a virtio network device on QEMU's user-mode
  network, and the hardware sets an e1000e that no driver takes.

### 2. The network service (implemented)

[The network service](#the-network-service) describes the result.

### 3. Sockets (implemented)

[Sockets](#sockets) describes the result. The decisions later phases build on:

- Data moves through rings in pages shared with the service and never through a
  message, so a port's throughput depends on lwIP and the copies, not on RPC.
- Every `Socket` call answers at once and the C library does the waiting, on the
  event, without the descriptor table's lock.
- Sockets are descriptors like any other, so `poll()`, `select()`, epoll, `dup()`
  and `read`/`write` need nothing of their own.

### 4. Name resolution (implemented)

[Name resolution](#name-resolution) describes the result. The decisions later phases
build on:

- The resolver is the network service's, not each program's, so a lookup is one call,
  the cache is shared, and the servers follow DHCP and the settings with no file to
  rewrite.
- A DNS server is an address and a port, which is how the suite points the interface at
  its fixture with an ordinary setting.
- DNS servers come from DHCP, router advertisements or the settings, per interface, so an
  IPv6-only network has servers too.

### 5. The laptop's Ethernet (implemented)

[RTL8168](../drivers/ethernet.md#rtl8168) describes the driver. The decisions
later phases build on:

- Drivers share the `ethernet` class half (`ethernet::Device`), so the suite's
  QEMU checks cover what a new driver does not reimplement, and a driver is only
  its hardware.
- The network service asks DHCP servers for DNS servers explicitly. QEMU's server
  sends them unasked, so only a real network shows a missing request.
- `net connect` is the hand check for TCP on real hardware.

### 6. Time, TLS and HTTP (implemented)

[The clock](#the-clock), [OpenSSL](../ports/openssl/README.md),
[curl](../ports/curl/README.md) and the [Python modules](../ports/python/README.md)
describe the results. The decisions later phases build on:

- The network service sets the clock with its own SNTP client, through its own resolver,
  and the `clock` right is what lets it; nothing else holds that right but the test service.
- OpenSSL is configured on the build machine by its own `Configure` and compiled object by
  object with the flags its Makefile names, so OpenSSH and other ports link the same
  `libcrypto.so` and `libssl.so`, found through the SDK's `openssl` package.
- One trust store, `/Desktop/Data/ssl/cert.pem`, serves OpenSSL, curl and Python; test images
  add the suite's CA to it.
- `AT_HWCAP` reaches every process, and pipe ends honor `O_NONBLOCK`; ports assume both.
- The suite's HTTP and HTTPS fixtures in `tools/run.py` are what a later port's tests fetch
  from.

### 7. SSH (implemented)

[The OpenSSH port](../ports/openssh/README.md) describes the result. The decisions later
phases build on:

- The C library supplies what POSIX ports expect where the system has nothing underneath:
  `posix_spawn` over the Loader in place of `fork` and `exec`, a one-user database in place
  of `/etc/passwd` (see [the C library](../library/README.md#the-c-library)).
  A port rewrites its forks into `posix_spawn` rather than the system growing `fork`.
- A stream message carries at most 32 KiB, under the kernel's channel limit; the C library
  splits larger writes. The traffic class is a socket option like the others.
- The suite's SSH fixture is the host's own `sshd`, started per connection in inetd mode with
  keys made for the run, so no credential for the developer's account is kept in the tree.
- `sshd` needs pseudo-terminals and `ssh-agent` needs Unix-domain sockets; neither exists
  yet, and nor does `fork` for `ProxyCommand`.

## Keeping Wi-Fi open

Wi-Fi for the laptop's Intel card is described in
[Wi-Fi](../drivers/wireless.md). The decisions above that keep it from being a
redesign:

- **Data and control are separate interfaces.** A Wi-Fi driver implements
  `ethernet` for data and hands out its `Wireless` control half, for scanning,
  joining and link status, from `Ethernet.wireless`. The network service never calls
  it and never learns about 802.11.
- **The handshake has a home either way.** With OpenBSD's `net80211`, WPA2's
  four-way handshake runs inside the driver's 802.11 layer. With a separate
  supplicant service (wpa_supplicant), EAPOL frames travel over the `wireless`
  control interface, as Linux's nl80211 control port carries them, and never
  through the IP stack. The `ethernet` class does not need to change for either.
- **Link state is more than up and down.** `linkState` reports a medium-neutral
  state (down, connecting, up) and a link identity that changes on roaming, so the
  service restarts DHCP and router discovery when the network behind an interface
  may have changed, not only when the link drops.
- **Several interfaces at once.** Interfaces are found dynamically and keyed by
  MAC; configuration is per interface; nothing assumes `ethernet/0` is the only
  one. Wired is preferred to wireless by choosing lwIP's default interface for
  IPv4 and by route hooks for a shared IPv4 subnet and for IPv6 (see
  [Routing](#the-network-service)); lwIP's
  subnet-then-default model is enough for one preference, and a routing table of
  the service's own waits for something that needs per-destination routes.
- **Addresses come and go.** Sockets bound to an address that disappears fail
  rather than hang, and DNS servers are queried per lookup rather than written
  into a file.
- **Headroom and MTU are reported, not assumed.** Wi-Fi drivers often need
  headroom for their own headers; `info` carries it from the first driver.
- **Firmware and secrets.** Intel's cards need firmware files, which
  [firmware/](../firmware/README.md) already distributes for AmdGpu. Network passwords need a
  secret store, which does not exist and is not needed before Wi-Fi.

## Later

- Offloads: checksum first (virtio-net and the Realtek both offer it; lwIP can
  disable software checksums per interface), then segmentation.
- Unix-domain sockets and `socketpair`, for `ssh-agent`, D-Bus-style services and
  ports that expect them. These belong in libc and a local broker, not in lwIP.
- Per-process network policy: today any process that can open a service can open
  `network`. Restricting service discovery restricts networking, which the
  [Electron proposal](../ports/electron/README.md)'s renderer confinement needs.
- ICMP sockets for `ping` without raw-socket authority, as Linux's ping sockets do.
- Throughput measurement against a host fixture, with `--trace`, before
  committing to the ring transport for driver frames or replacing lwIP.

## Open questions

- Whether `sshd` is wanted, or only the client.
- Whether an inbound path from the host into QEMU (`hostfwd`) is worth testing
  before `sshd` exists.
