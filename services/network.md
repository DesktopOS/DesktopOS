# Networking

This is a proposal. Nothing in it is implemented yet. It covers the path from a
virtio network device in QEMU to DNS, HTTP(S) and SSH on the laptop's wired
Ethernet, and the decisions that keep Wi-Fi a later addition rather than a
redesign.

## Shape

```text
applications (curl, ssh, python)
  libc sockets, getaddrinfo, poll      library/base-cpp + mlibc sysdeps
        | Network / Socket channels (control, Cap'n Proto)
        | per-socket shared rings + readiness event (data)
        v
network service                        lwIP, one executor thread
  interfaces, routing, DHCP, SLAAC, ARP/ND, loopback, DNS server list, SNTP
        | Ethernet channel per device (control, Cap'n Proto)
        | driver-owned shared frame pools (data)
        v
drivers: VirtioNet (QEMU), Realtek (laptop), later a Wi-Fi driver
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

## Library choices

| Need | Proposed | Why | Alternatives set aside |
|---|---|---|---|
| TCP/IP | [lwIP](https://savannah.nongnu.org/projects/lwip/) 2.2, submodule in `external/lwip` | C, BSD licensed, IPv4 and IPv6, TCP, UDP, DHCP, SLAAC, ARP/ND, loopback, SNTP. Its raw (callback) API runs on one thread with no OS layer (`NO_SYS=1`), which matches a service executor. | smoltcp and Fuchsia's Netstack3 need a Rust toolchain; gVisor netstack needs Go; LKL and rump kernels bring a foreign kernel's threading and memory model; picoTCP is GPL and unmaintained. |
| TLS and crypto | OpenSSL 3 | CPython's `ssl` and `hashlib` support only OpenSSL-compatible libraries, and OpenSSH and curl build against it. One library serves all three. | mbedTLS and wolfSSL do not serve Python's `ssl`. BoringSSL has no stable API and CPython does not support it; Chromium brings its own copy regardless (see [Electron](../ports/electron/README.md)). |
| HTTP | libcurl and the `curl` tool | The expected client, and a library other ports link. | |
| SSH | OpenSSH portable | `ssh`, `scp`, `sftp`, `ssh-keygen` behave as users expect, and `sshd` can follow. | Dropbear is smaller but its client differs from OpenSSH in configuration and agent behavior. |
| Name resolution | mlibc's resolver first | Already in the C library: `/etc/hosts`-style lookups and DNS over UDP through our sockets. | c-ares, or a caching resolver service, if mlibc's proves too limited (no TCP fallback, minimal caching). |
| Compression | zlib | curl, OpenSSH and Python's `zlib`, which is missing today. | |
| Trust store | Mozilla's CA bundle as distributed by curl | One PEM file in the system volume that OpenSSL is configured to read. | |

lwIP's known limits are throughput (no SACK, one thread) and a simple routing
model (subnet match, then the default interface). Keeping it behind the network
service and our own socket protocol means it can be replaced without touching
drivers or applications if measurements call for it. Its own sockets layer
(`LWIP_SOCKET`) is not used: sockets are implemented in the client's libc over
our protocol.

## Prerequisites outside networking

These are gaps in existing architecture that sockets would expose. Each is its
own phase and commit, testable without a network.

### Readiness without polling

`poll()` and `select()` today ask each descriptor's `readiness` and sleep 1 ms
between rounds ([sysdeps.cpp](../library/base/mlibc/sysdeps.cpp)), and a stream's
readiness is an RPC round trip. That is acceptable for a shell and wrong for an
SSH session or a server with many connections.

Proposal: a kernel **Event** object carrying a small set of signal bits that any
holder with the right can set and clear, observable through `objectWaitAsync` as
a level source with a signal mask (the call's `options` is currently required to
be zero). A socket's event carries bits such as readable, writable, error and
hang-up set by the service, and bits set by the client to ring the service's
doorbell. `poll()` binds each descriptor's event to a per-call port and waits
with the timeout. Pipes and console streams can adopt the same object, removing
the 1 ms loop for every descriptor kind. This is also the base that an
`epoll`-like interface for libuv or Chromium would build on later.

### Waiting outside the descriptor table lock

[files.cpp](../library/base-cpp/files.cpp) serializes every descriptor operation
on one process-wide lock and executor. Pipe waits release it; a blocking read of
an RPC-backed stream does not, so one thread blocked reading stalls every other
thread's file operations. A thread blocked in `recv()` while another sends on the
same socket is normal for threaded programs, Python included. Socket data paths
therefore wait on the socket's event after releasing the table lock, as pipes do,
and do no RPC on the data path at all.

### Setting the wall clock

The real-time clock comes only from the CMOS RTC on the PC and the PL031 on the
virt board, read once at boot, and nothing can set it. TLS certificate validation
needs a correct date. The network service will run SNTP (lwIP's `sntp` app) and
needs a system call to set the real-time offset, guarded by a `System` right
granted through its manifest. Writing the time back to the RTC is optional.

## Phases

Each phase ends with something `tools/run.py test <arch> --headless` exercises on
both architectures, unless noted.

### 1. The `ethernet` device class and VirtioNet

- `drivers/ethernet.capnp`: `info` (MAC address, MTU, maximum frame, required
  headroom, offload capabilities, medium), `linkState(since)` using the
  generation pattern of the audio service's `masterVolume`, and the frame path.
- Frame path: the driver owns a receive pool and a transmit pool in DMA-capable
  pagesets and shares them read/write with its client, as the audio service
  shares input pools. Receive delivers batches of (buffer, length) leases that the
  client returns; transmit acquires a buffer, the client writes a frame and
  submits it, and completion frees it. RPC carries metadata in batches, never
  frame bytes. If measurement shows the batch RPC dominates, the same pools move
  to shared descriptor rings with Event doorbells without changing ownership.
- `drivers/virtionet`: virtio-net over `libvirtio` with one receive and one
  transmit queue, MSI-X where available, no offloads at first. Advertises
  `pci:1af4:1041` and the transitional `1000`.
- QEMU runs get an explicit `-netdev user` with `virtio-net-pci` in the virtio
  set, replacing the default NIC the x86_64 runs carry today.
- Test: open `ethernet/0`, read the MAC, wait for link, send an ARP request for
  QEMU's gateway `10.0.2.2` and receive the reply. This needs no stack.

### 2. The network service

- `services/network`: lwIP with `NO_SYS=1` on one executor thread. Timers come
  from an executor timer driving `sys_check_timeouts`. Received frames become
  custom pbufs referencing the driver's pool, so the stack reads them in place
  and the lease returns when the pbuf is freed.
- One lwIP `netif` per bound `ethernet` device, found through the Device
  Registry and followed as devices come and go. Loopback always exists.
- Per-interface configuration from a `network` settings domain keyed by MAC
  address: DHCP by default, or static addresses, plus DNS overrides. See
  [settings](../library/settings.md).
- DHCPv4 first; IPv6 link-local and SLAAC once IPv4 works. Interface and protocol
  counters through the [Stats service](stats.md).
- A `net` tool in `apps/`, like [`battery`](../apps/power/battery.cpp), that
  prints interfaces, addresses, routes and DNS servers.
- Test: the interface reaches `10.0.2.15` from QEMU's DHCP server, and an echo
  request from the service to `10.0.2.2` is answered.

### 3. Sockets

- `services/network/network.capnp`: `Network.socket(domain, type, protocol)`
  returns a `Socket` channel with `bind`, `connect`, `listen`, `accept`,
  `shutdown`, socket options and names, plus a shared pageset and an Event.
- The pageset holds two single-producer rings: bytes for stream sockets,
  length-prefixed datagrams with addresses for datagram sockets. A `send()`
  copies into the transmit ring and sets the doorbell bit; a `recv()` copies out
  of the receive ring or waits on the event. One copy each way, as on other
  systems.
- Addresses travel as a union of IPv4 and IPv6 in every schema from the start,
  never as a 32-bit integer.
- libc: `FileOperations` gains socket entries, and the mlibc sysdeps for
  `socket`, `connect`, `bind`, `listen`, `accept`, `send*`/`recv*` including
  `sendmsg`/`recvmsg`, `getsockopt`/`setsockopt`, `getsockname`/`getpeername`,
  `shutdown`, `O_NONBLOCK` through `fcntl`, and `FIONREAD` call them.
- When the service exits, each socket's channel closes and its operations fail
  with `ECONNRESET` or `ENETDOWN`; nothing restores connections.
- Tests: TCP and UDP over loopback inside the guest, which need nothing from the
  host; nonblocking connect with `poll()`; a TCP exchange with a fixture echo
  server that `tools/run.py` starts on the host, reached at `10.0.2.2`.

### 4. Name resolution

- mlibc's `getaddrinfo` runs as is over our UDP sockets. An overlay in
  [tools/mlibc-overlay.py](../tools/mlibc-overlay.py) replaces its read of
  `/etc/resolv.conf` with a `Network.dnsServers` query, so the servers follow
  DHCP and interface changes with no file to rewrite. A hosts file for
  `localhost` lives in the system volume.
- Test: lookups against a fixture DNS server on the host, selected by a test-only
  setting. Lookups through QEMU's forwarder at `10.0.2.3` depend on the host's
  internet connection, so they are a manual check.

### 5. The laptop's Ethernet

This needs only phase 1's contract and can start once it is settled.

- The HP EliteBook 745 G6 has a Realtek Ethernet function with four companion
  functions (see [drivers](../drivers/README.md#devices-with-no-driver)), which
  suggests an RTL8111 variant with DASH management. The first step is a capture
  from Linux on the laptop, as for the [AMD GPU](../drivers/amdgpu/README.md):
  `lspci -nnvv` for the functions, and r8169's `dmesg` lines for the chip's XID
  and any `rtl_nic` firmware it loads.
- `drivers/rtl8169` (name settled by the capture): descriptor rings, MSI or
  MSI-X, PHY bring-up and link through MII, and a reset on bind, since a network
  boot leaves the firmware's PXE driver state in the device. FreeBSD's `re(4)` is
  BSD licensed and a usable reference; Linux r8169 is GPL and can inform
  behavior but not be copied. The companion DASH functions stay unbound.
- PciBus already powers the function down when no driver binds and wakes it
  before offering it to a driver installed later.
- Real-hardware runs use network boot and [kept logs](output.md#kept-logs). The
  firmware's PXE boot over the same port shows the hardware and cabling work
  before the driver does.
- Exit evidence (manual, on the laptop): DHCP on the LAN, `net` shows the lease,
  and a lookup and TCP connection to a machine on the LAN succeed.

### 6. Time, TLS and HTTP

- The clock system call and SNTP from the prerequisites.
- Ports: zlib, OpenSSL 3 (with `getentropy` from the
  [kernel generator](../kernel/random.md)), the CA bundle, libcurl and `curl`.
- Python: `_socket`, `select`, `_ssl`, `_hashlib` and `zlib` modules, removing
  the networking and zlib rows from the [port's limitations](../ports/python/README.md).
- Test: HTTP and HTTPS fetches from a host fixture server, the latter with a
  test CA installed only in test builds.

### 7. SSH

- OpenSSH portable: `ssh`, `scp`, `sftp`, `ssh-keygen`, with keys and
  `known_hosts` under `/Home`. The client needs a raw-mode terminal, which zsh's
  line editor already uses, and no pseudo-terminal.
- Test: `ssh-keygen`, and a connection to an `sshd` that `tools/run.py` starts on
  the host on a high port with a test host key (macOS ships `sshd`).
- Later: `sshd` needs pseudo-terminals, and `ssh-agent` needs Unix-domain
  sockets. Neither exists yet.

## Keeping Wi-Fi open

A Wi-Fi driver for the laptop's Intel card is a separate project, likely a port
of OpenBSD's `iwx`/`iwm` with its `net80211` layer, or a FreeBSD equivalent. The
decisions above that keep it from being a redesign:

- **Data and control are separate interfaces.** A Wi-Fi driver implements
  `ethernet` for data, unchanged, and a second `wireless` class for scanning,
  association, keys and regulatory state. The network service never learns about
  802.11.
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
  one. A route metric that prefers wired over wireless needs lwIP's
  `LWIP_HOOK_IP4_ROUTE` and its IPv6 counterpart rather than lwIP's
  single-default model; that is the first point at which the service needs its
  own routing table.
- **Addresses come and go.** Sockets bound to an address that disappears fail
  rather than hang, and DNS servers are queried per lookup rather than written
  into a file.
- **Headroom and MTU are reported, not assumed.** Wi-Fi drivers often need
  headroom for their own headers; `info` carries it from the first driver.
- **Firmware and secrets.** Intel's cards need firmware files, which
  `drivers/firmware` already distributes for AmdGpu. Network passwords need a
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
- A shell indicator, which waits for Wi-Fi, where it matters.
- Throughput measurement against a host fixture, with `--trace`, before
  committing to the ring transport for driver frames or replacing lwIP.

## Open questions

- Whether `sshd` is wanted, or only the client.
- Whether an inbound path from the host into QEMU (`hostfwd`) is worth testing
  before `sshd` exists.
- The Realtek chip and whether it loads firmware: settled by the Linux capture.
