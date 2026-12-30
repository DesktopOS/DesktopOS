/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   One network interface
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include "resolver.h"
#include "stack.h"

#include <base/channel.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <ethernet.capnp.h>
#include <ethernet.rpc.h>
#include <functional>
#include <lwip/ip4_addr.h>
#include <lwip/ip_addr.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <string>
#include <vector>

namespace desktop::network {

// What the system.network settings say about one interface. See settings.json beside this file.
struct Configuration {
  bool enabled = true;
  bool dhcp = true;

  // The static address, when `dhcp` is false. All zero when the settings named none or one that did
  // not parse, which leaves the interface without an address.
  ip4_addr_t address{};
  ip4_addr_t netmask{};
  ip4_addr_t gateway{};

  // Used in place of what DHCP and router advertisements supply, when not empty.
  std::vector<DnsServer> dns;

  // The system's host name, which DHCP tells the server. Empty to tell it none.
  std::string hostName;

  bool operator==(const Configuration &other) const;
};

// An lwIP netif over one device of the ethernet class: it claims the device's frame path, gives
// received frames to lwIP in place, copies transmitted ones into the device's pool, follows the
// link and runs DHCP. See drivers/ethernet.md for the device's side.
class Interface {
public:
  using Lookup = std::function<Configuration(const uint8_t *hardwareAddress)>;

  // `lookup` gives the interface's settings once the device has said what its address is.
  Interface(Stack &stack, std::string name, base::Channel channel, Lookup lookup);
  ~Interface();
  Interface(const Interface &) = delete;
  Interface &operator=(const Interface &) = delete;

  // Describes the device and, unless its settings disable it, claims it and adds the netif.
  base::Task run();

  // Applies changed settings to an interface in use: addressing, DNS servers and the host name.
  void apply(const Configuration &configuration);

  // Lets the device go because the settings disable it. The interface stays, so the service does
  // not claim the device again until they enable it.
  void disable();
  bool disabled() const { return disabled_; }

  // Marks a disabled or withdrawn interface for removal once idle, so the device can have a new
  // one.
  void forget() { forgotten_ = true; }
  bool forgotten() const { return forgotten_; }

  // Whether the device has described itself, so `hardwareAddress` is known.
  bool described() const { return described_; }
  const uint8_t *hardwareAddress() const { return address_; }

  // The device was withdrawn: take the netif out of lwIP and stop asking the device for anything.
  // The object stays until `idle`, since lwIP may still hold received frames.
  void retire();
  bool idle() const { return finished_ && !lent_ && !running_; }

  const std::string &name() const { return name_; }
  const netif &lwip() const { return netif_; }

  // Whether the device is a radio, whose interface off-link traffic uses only when no wired one
  // can carry it. Known once the device has described itself.
  bool wireless() const { return wireless_; }
  bool added() const { return added_; }

  // The servers the settings name, or else those the current DHCP lease named followed by those
  // router advertisements named.
  const std::vector<DnsServer> &dnsServers() const {
    return configuration_.dns.empty() ? dnsServers_ : configuration_.dns;
  }

  // What the interface has moved since it was created.
  struct Counters {
    uint64_t receivedFrames = 0;
    uint64_t receivedBytes = 0;
    uint64_t receiveDrops = 0;
    // The driver's own count, as of the last frames it delivered.
    uint64_t overruns = 0;
    uint64_t sentFrames = 0;
    uint64_t sentBytes = 0;
    uint64_t sendDrops = 0;
    uint64_t mergedAcknowledgments = 0;
  };
  const Counters &counters() const { return counters_; }

  // From the DHCP option hook.
  void dhcpOption(uint8_t option, uint8_t length, pbuf *packet, uint16_t offset);

  // From a router advertisement's RDNSS options (RFC 8106): servers and their lifetimes in
  // seconds, where zero withdraws a server and 0xffffffff never expires.
  void advertisedDns(const std::vector<std::pair<ip6_addr_t, uint32_t>> &servers);

  // From lwIP's status and link callbacks, and after a frame carrying a DHCP reply.
  void statusChanged();

private:
  // A received frame as lwIP sees it: a pbuf over the driver's buffer, whose free returns the
  // buffer.
  struct Received {
    pbuf_custom custom;
    Interface *owner;
    uint32_t buffer;
  };

  static err_t initialize(netif *netif);
  static err_t linkOutput(netif *netif, pbuf *packet);
  bool mergeAcknowledgment(const pbuf *packet);
  static void freeReceived(pbuf *packet);

  base::Task receive();
  base::Task acquire();
  void starved();
  base::Task followLink();
  base::Task flushTransmit();
  base::Task flushReleases();
  void returned(uint32_t buffer);
  void stop();

  // Drops expired advertised servers, rebuilds dnsServers_, and arms an lwIP timeout for the next
  // expiry.
  void refreshDns();
  static void expireDns(void *state);

  Stack &stack_;
  std::string name_;
  Lookup lookup_;
  Configuration configuration_;
  // The host name lwIP's netif points at, which DHCP sends. Changed only together with that
  // pointer, since a string may move its characters when it is assigned.
  std::string hostName_;
  bool dhcpRunning_ = false;
  bool described_ = false;
  bool disabled_ = false;
  bool forgotten_ = false;
  base::rpc::Client transport_;
  rpc::Ethernet::Client device_;

  uint8_t address_[6] = {};
  uint32_t mtu_ = 0;
  uint32_t maxFrame_ = 0;
  uint32_t headroom_ = 0;
  bool wireless_ = false;

  base::Pageset pages_;
  base::Vmar mapping_;
  uint8_t *pool_ = nullptr;
  uint32_t stride_ = 0;
  uint32_t bufferSize_ = 0;
  uint32_t receiveBuffers_ = 0;
  uint32_t transmitBuffers_ = 0;

  std::vector<Received> received_;
  // Receive buffers lwIP has freed, returned with the next receive or release.
  std::vector<uint32_t> returned_;
  // How many receive buffers lwIP holds.
  uint32_t lent_ = 0;
  // Whether the receive loop is handing frames to lwIP, during which freed buffers wait for its
  // next call rather than a release of their own.
  bool delivering_ = false;
  bool releasing_ = false;

  // Transmit buffers acquired and not yet written, and frames written and not yet sent.
  std::vector<uint32_t> stash_;
  std::vector<std::pair<uint32_t, uint32_t>> outgoing_;
  bool flushing_ = false;

  // Whether a frame has been refused for want of a transmit buffer since TCP was last told to try
  // again (Stack::resumeTcp).
  bool refused_ = false;

  // Since when, in monotonic microseconds, the interface has had no transmit buffer for the frames
  // it sends, or zero; how many it has dropped since; and whether it has said so. See starved.
  uint64_t starvedSince_ = 0;
  uint64_t starvedDrops_ = 0;
  bool starvedWarned_ = false;

  // When the last frames arrived, in monotonic microseconds, or zero before any have.
  uint64_t lastReceived_ = 0;

  netif netif_{};
  bool added_ = false;
  bool finished_ = false;
  uint64_t linkIdentity_ = 0;
  ip4_addr_t announced_{};

  // Coroutines of this interface still running, which keep it from being destroyed.
  uint32_t running_ = 0;

  Counters counters_;
  // The DNS servers the last DHCP reply named, and whether a reply received since the last frame
  // was delivered named any.
  std::vector<DnsServer> offeredDns_;
  bool dhcpReplied_ = false;
  std::vector<DnsServer> leasedDns_;
  struct Advertised {
    DnsServer server;
    // Monotonic microseconds, or zero for never.
    uint64_t expires;
  };
  std::vector<Advertised> advertisedDns_;
  std::vector<DnsServer> dnsServers_;
};
// The interface an lwIP netif belongs to, or null for loopback and tunnels.
Interface *interfaceOf(const netif *netif);

// The netif, of any kind, that has `address` as its own, or null.
netif *holderOf(const ip_addr_t &address);

// Whether `address` is on the link a device interface is on: in its IPv4 subnet, link-local, or in
// an IPv6 prefix there.
bool isOnLink(const netif &netif, const ip_addr_t &address);

// Whether `address` is this machine's own, or on a link a device interface is on: what tunnels'
// routes never apply to. A link-local one is on every link.
bool isNearby(const ip_addr_t &address);

// Whether off-link traffic should leave through `candidate` rather than `chosen`, among interfaces
// that can both carry it: wired before wireless, so a laptop on a cable uses the cable while its
// radio stays joined. Null `chosen` loses to anything.
bool preferredRoute(const netif *candidate, const netif *chosen);

// Where off-link IPv6 traffic leaves: the preferred interface whose link is up, with an address
// beyond link-local and a router advertised to it. Null when none has both.
netif *ipv6Default();

// Whether traffic from `local` reaches `remote`, as a connect asks before it is made, and the
// address it would leave from: `local` unless that is the unspecified address, else the one lwIP
// chooses. From a tunnel's address only that tunnel's routes are reached. Held for a tunnel's
// provider within OutsideTunnels (tunnel.h), as its sends are. lwIP sends what it has no route for
// through the default interface, where it is dropped for want of a gateway or router; this reports
// that as unreachable, as is an off-link IPv6 destination with only a link-local address to send
// from, which no router forwards.
bool route(const ip_addr_t &local, const ip_addr_t &remote, ip_addr_t &source);
} // namespace desktop::network
