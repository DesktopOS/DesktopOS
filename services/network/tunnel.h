/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tunnels
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include "interface.h"
#include "reach.h"
#include "resolver.h"
#include "routes.h"
#include "socket.h"
#include "stack.h"

#include <base/channel.h>
#include <base/event.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <lwip/netif.h>
#include <memory>
#include <network.capnp.h>
#include <network.rpc.h>
#include <network/tunnel.h>
#include <string>
#include <vector>

namespace desktop::network {

class Tunnels;

// One tunnel: an lwIP netif carrying IP packets with no link layer, the pages it shares with the
// program that provides it, and the Tunnel channel it serves. What lwIP sends into it is copied to
// the outgoing ring, and what the provider puts in the incoming ring is checked and given to lwIP,
// a bounded number at a time so a busy tunnel never holds up the other interfaces. The tunnel stays
// until its provider's channel has closed. See services/network.md#tunnels.
class Tunnel : public rpc::Tunnel::Service, public std::enable_shared_from_this<Tunnel> {
public:
  Tunnel(Tunnels &table, std::shared_ptr<const Reach> reach, Socket::Payer payer);
  ~Tunnel() override;
  Tunnel(const Tunnel &) = delete;
  Tunnel &operator=(const Tunnel &) = delete;

  // Creates the pages, event and channel, and starts serving. Throws when anything cannot be
  // created.
  void start();

  // The provider's handles, held until Network.tunnel gives them out.
  Handed &handed() { return handed_; }

  // The program that provides it.
  const Reach &provider() const { return *reach_; }

  // Whether it has an interface, which it does once configured with an address, and its name and
  // lwIP's netif then.
  bool added() const { return added_; }
  const std::string &name() const { return name_; }
  netif &lwip() { return netif_; }
  const netif &lwip() const { return netif_; }

  const Interface::Counters &counters() const { return counters_; }

  // What its provider says of names, or null when that is nothing or there is no interface.
  const std::shared_ptr<const TunnelNames> &names() const { return names_; }

  // The page where a person signs in to its network, empty when its provider asks for no one to.
  const std::string &signInPage() const { return signInPage_; }

  base::rpc::Handled configure(ConfigureContext context) override;
  base::rpc::Handled signIn(SignInContext context) override;

private:
  static void ended(void *state);
  static err_t initialize(netif *netif);
  static err_t output(netif *netif, pbuf *packet, const ip4_addr_t *destination);
  static err_t outputIpv6(netif *netif, pbuf *packet, const ip6_addr_t *destination);

  // Puts a packet in the outgoing ring, for the provider to be told of at the end of the turn.
  err_t enqueue(const pbuf *packet);
  base::Task announce(std::shared_ptr<Tunnel> self);

  // Waits for the provider's bits.
  base::Task follow(std::shared_ptr<Tunnel> self);

  // Gives lwIP the packets in the incoming ring, up to a batch. True if more are waiting.
  bool deliver();

  // Whether a packet from the provider, whole in `packet`, is one it may send; a hop limit only a
  // neighbor's packet may have is lowered.
  bool allowed(pbuf *packet) const;

  // Takes the interface and its routes away.
  void remove();
  void close();
  void finish();

  friend Tunnel *tunnelOf(const netif *netif);

  Tunnels &table_;
  Stack &stack_;
  std::shared_ptr<const Reach> reach_;
  Socket::Payer payer_;

  base::Pageset pages_;
  base::Vmar mapping_;
  TunnelHeader *header_ = nullptr;
  uint8_t *outgoing_ = nullptr;
  uint8_t *incoming_ = nullptr;
  // The indices this service advances. The provider can write the header's copies, so they are only
  // stored there, and the provider's own are bounded by the ring before they count.
  uint32_t outgoingHead_ = 0;
  uint32_t incomingTail_ = 0;
  base::Event event_;
  std::unique_ptr<rpc::Tunnel::Server> server_;
  Handed handed_;

  netif netif_{};
  bool added_ = false;
  std::string name_;
  Interface::Counters counters_;
  std::shared_ptr<const TunnelNames> names_;
  std::string signInPage_;

  // A packet has been put in the outgoing ring this turn, and one refused since TCP was last told
  // to try again.
  bool announcing_ = false;
  bool refused_ = false;

  bool following_ = false;
  bool providerGone_ = false;
  bool finished_ = false;
  bool malformed_ = false;
};

// Every tunnel, and the routes into them. There is one of these per process, as there is one stack,
// since lwIP's routing hooks have no other way to it.
class Tunnels {
public:
  explicit Tunnels(Stack &stack);
  ~Tunnels();
  Tunnels(const Tunnels &) = delete;
  Tunnels &operator=(const Tunnels &) = delete;

  Stack &stack() { return stack_; }
  RouteTable &routes() { return routes_; }

  // Network.tunnel: a tunnel provided by the program `reach` describes and paid for by `payer`, its
  // provider's handles in `handed`. Zero or an errno.
  int open(std::shared_ptr<const Reach> reach, Socket::Payer payer, Handed &handed);

  const std::vector<std::shared_ptr<Tunnel>> &all() const { return tunnels_; }

  // What the tunnels say of names, oldest tunnel first.
  std::vector<std::shared_ptr<const TunnelNames>> names() const;

  // The smallest number no tunnel's interface has in its name.
  unsigned freeNumber() const;

  // Drops a finished tunnel, from a task of its own, since the caller may be the tunnel's own
  // server loop.
  void drop(Tunnel *tunnel);

private:
  base::Task dropLater(Tunnel *tunnel);

  Stack &stack_;
  RouteTable routes_;
  std::vector<std::shared_ptr<Tunnel>> tunnels_;
};

// The tunnel an lwIP netif is, or null for a device's or loopback.
Tunnel *tunnelOf(const netif *netif);

// The routes into every tunnel, or null while there are none.
const RouteTable *tunnelRoutes();

// Whether the program `reach` describes provides a tunnel, open now. No tunnel carries what its
// sockets send, whichever tunnel it provides: sent into its own, a packet would come back to it to
// be sent again, and two providers could pass one between them without end.
bool providesTunnel(const Reach &reach);

// While one of these exists made with `outside`, lwIP routes as if no tunnel had routes: held
// around the calls that send for a tunnel's provider. A socket bound to a tunnel's address still
// sends through that tunnel.
class OutsideTunnels {
public:
  explicit OutsideTunnels(bool outside);
  ~OutsideTunnels();
  OutsideTunnels(const OutsideTunnels &) = delete;
  OutsideTunnels &operator=(const OutsideTunnels &) = delete;

private:
  bool before_;
};

// The netif of the tunnel whose routes carry `destination`, for lwIP's routing hooks, or null.
netif *tunnelFor(const Address &destination);
} // namespace desktop::network
