/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tunnels
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <atomic>
#include <base/clock.h>
#include <base/ring.h>
#include <base/system/event.h>
#include <desktop/export.h>
#include <memory>
#include <mutex>
#include <network/address.h>
#include <span>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

// A tunnel is a network interface whose other end is a program, its provider, rather than a device:
// the packets this machine sends to the tunnel's routes are the provider's to deliver, and the ones
// the provider gives back arrive as if from the network. VPN clients are providers. See
// services/network.md#tunnels.
namespace desktop::network {

// What the service and the provider share: this header, then two rings of packets in the pages
// Network.tunnel returns, and the event pair both signal. The outgoing ring holds packets leaving
// this machine, which the service writes and the provider reads; the incoming ring holds packets
// arriving, the other way round.
//
// A packet in a ring is its length, as 32 bits, and then its bytes, padded to 4. Either may run
// past the ring's end and on from its start, as <base/ring.h> copies. Indices run freely. The
// producer writes the packet, then stores its index with release order; the consumer loads that
// with acquire order, and stores its own the same way once it has copied the packet out.
//
// The consumer clears its bit (kTunnelPackets), and only then finds a ring empty and waits; the
// producer sets that bit after storing its index. A producer that finds too little room sets the
// ring's `wanted` word, looks once more, and waits for kTunnelRoom; a consumer that has freed half
// a ring takes the word back to zero and signals, if it was set. Both put a sequentially consistent
// fence between the store and the load.
struct TunnelHeader {
  // Written by the service, which keeps its own copies of the indices and never reads them back.
  alignas(64) std::atomic<uint32_t> outgoingHead{0};
  std::atomic<uint32_t> incomingTail{0};

  // Written by the provider.
  alignas(64) std::atomic<uint32_t> incomingHead{0};
  std::atomic<uint32_t> outgoingTail{0};

  // Nonzero when a ring's producer waits for room. Written by both.
  alignas(64) std::atomic<uint32_t> outgoingWanted{0};
  std::atomic<uint32_t> incomingWanted{0};
};

// The pages begin with the header, and each ring starts on a page of its own: the outgoing one,
// then the incoming one.
inline constexpr uint32_t kTunnelHeaderSize = 4096;
inline constexpr uint32_t kTunnelRingSize = 1024 * 1024;
inline constexpr size_t kTunnelPagesSize = kTunnelHeaderSize + 2 * size_t{kTunnelRingSize};

// What either side signals on the other's end: there are packets in the ring it reads, or room in
// the one it writes.
inline constexpr uint32_t kTunnelPackets = userSignal(0);
inline constexpr uint32_t kTunnelRoom = userSignal(1);

// The smallest MTU a tunnel may have, which is the least IPv6 runs over, and the largest, which is
// also the largest packet.
inline constexpr uint32_t kTunnelMinMtu = 1280;
inline constexpr uint32_t kTunnelMaxMtu = 65535;

// What a packet of `length` bytes takes of a ring.
inline constexpr uint32_t tunnelSpace(uint32_t length) {
  return static_cast<uint32_t>(sizeof(uint32_t)) + ((length + 3) & ~3u);
}

// Whether a ring with this much in it has room worth telling a waiting producer of. A packet of any
// size fits then.
inline constexpr bool tunnelRoomy(uint32_t used) { return used <= kTunnelRingSize / 2; }

static_assert(sizeof(TunnelHeader) <= kTunnelHeaderSize);
static_assert(tunnelSpace(kTunnelMaxMtu) <= kTunnelRingSize / 2);

// How a tunnel is set up, all of it replaced at once.
struct TunnelConfiguration {
  uint32_t mtu = kTunnelMinMtu;
  // This machine's addresses in the tunnel: at most one of each family. With none, the machine has
  // no interface for the tunnel until a later configuration gives one.
  std::vector<Address> addresses;
  // Where packets are to go through the tunnel, each of a family with an address above. The subnets
  // the machine's other interfaces are on come first, whatever these say. A zero length carries
  // everything else of that family, as an exit node does.
  std::vector<Prefix> routes;
  // The DNS servers of the networks the tunnel leads to, asked on port 53 in this order. They are
  // reached as any address is, so one in the tunnel needs a route above.
  std::vector<Address> dnsServers;
  // The domains whose names those servers are asked about, such as "example.com", which holds every
  // name under it. An address's name is asked about under in-addr.arpa or ip6.arpa. Of two tunnels
  // with a domain a name is in, the longer domain's is asked. With none, the servers are asked
  // about every name in no other tunnel's domain, in place of the machine's own.
  std::vector<std::string> dnsDomains;
  // The domains a name without a dot is looked up in, in order, before it is looked up as it is.
  std::vector<std::string> searchDomains;
};

// A provider's end of one tunnel, from opening it until this is destroyed, which takes the
// interface, its addresses and its routes away. Needs `network:tunnel` in the program's manifest.
//
// The network service never sends a provider's own sockets into a tunnel, its own or another's, so
// what it sends to its peers leaves by the machine's other interfaces whatever the routes say. What
// a provider looks up is asked of the machine's own DNS servers, whatever the tunnels say of names.
//
// One thread may receive while another sends and a third configures. Errors are errno values, and
// ENETDOWN once the network service has ended: the tunnel is gone then, and another may be opened.
class Export TunnelProvider {
public:
  TunnelProvider();
  ~TunnelProvider();
  TunnelProvider(const TunnelProvider &) = delete;
  TunnelProvider &operator=(const TunnelProvider &) = delete;

  // Opens a tunnel, which is no interface until it is configured. EACCES without `network:tunnel`,
  // ENOSPC when the machine has as many as it allows.
  int open();

  // Replaces the tunnel's configuration. Connections on an address it keeps go on. EINVAL for an
  // address no interface may have, a route of a family with no address, an MTU out of range, a DNS
  // server that is not a unicast address beyond this machine and its links, a domain that is not a
  // name, domains without servers, or any of those without an address. EADDRINUSE for an address
  // another interface has, ENOSPC for more routes, domains or servers than the service keeps.
  // Nothing changes on failure.
  int configure(const TunnelConfiguration &configuration);

  // Says that a person has to sign in to the tunnel's network, and at which page, or with an empty
  // URL that none has to. The system shows it with the provider and opens it when the person asks.
  // EINVAL for anything but an http or https URL in printable ASCII, of at most 4096 characters.
  int signIn(const std::string &url);

  // Takes the tunnel away, as destroying this does, while other threads may be using it. One that
  // waits to receive or send then fails with ENETDOWN, as does a later wait.
  void close();

  // The interface's name, such as "tunnel/0", and its index (if_nametoindex), as of the last
  // configuration; empty and zero while there is none.
  const std::string &name() const;
  uint32_t index() const;

  // Takes the oldest packet this machine has sent into the tunnel, an IP packet without any link
  // header, waiting for one until `deadline`. ETIMEDOUT when none came, EMSGSIZE when it did not
  // fit, which drops it. `packet` need never be larger than the MTU. A zero deadline takes a packet
  // that is there already and asks the kernel nothing when there is none, for a provider that takes
  // several at once.
  int receive(std::span<uint8_t> packet, size_t &length, base::Deadline deadline = base::kForever);

  // Gives this machine a packet that came through the tunnel, waiting for room until `deadline`.
  // The service drops one that is not for the tunnel's address, or is not from somewhere the
  // tunnel's routes reach. With `more`, another send follows at once, and the service may not be
  // told of this one until a send without it.
  int send(std::span<const uint8_t> packet, bool more = false,
           base::Deadline deadline = base::kForever);

private:
  struct State;
  std::unique_ptr<State> state_;
};
} // namespace desktop::network
