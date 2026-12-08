/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tunnel routes
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <network/address.h>
#include <vector>

// Which tunnel carries each destination. Only tunnels have routes here: the subnets device
// interfaces are on, which come first, and the default interface, which comes last, are lwIP's.
// Kept free of lwIP so the host test can check it. See services/network.md#routing.
namespace desktop::network {

class Tunnel;

class RouteTable {
public:
  struct Route {
    Prefix prefix;
    Tunnel *tunnel = nullptr;

    // Whether the route is for particular networks, whose hosts count as the local network. One for
    // everything, as an exit node's is, or for a large part of it leads to the internet.
    bool specific() const;
  };

  // Makes `prefixes` the routes of `tunnel`, in place of those it had. Bits past a prefix's length
  // are ignored, and so is a prefix given twice.
  void replace(Tunnel *tunnel, const std::vector<Prefix> &prefixes);

  // The route for `destination`: the longest prefix that holds it, and of the same prefix in two
  // tunnels the one whose tunnel had it first. Null when no tunnel carries it, as none does an
  // address that means something only to this machine or the link it is on.
  const Route *find(const Address &destination) const;

  // The same among the routes of `tunnel` alone, which is what decides for traffic from its
  // address.
  const Route *find(const Address &destination, const Tunnel *tunnel) const;

  // Every route: IPv4 first, then the longest prefixes, then in order of address.
  const std::vector<Route> &all() const { return routes_; }
  bool empty() const { return routes_.empty(); }

private:
  std::vector<Route> routes_;
};

// Whether a tunnel may carry `address` at all: a unicast address with a meaning beyond this machine
// and its links.
bool tunnelable(const Address &address);
} // namespace desktop::network
