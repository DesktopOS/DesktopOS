/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Network reach
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <cstdint>
#include <deque>
#include <memory>
#include <network/address.h>
#include <string>
#include <string_view>
#include <vector>

// What a program may reach through the network service, and where an address leads. Kept free of
// lwIP so the host test can check the classification. See services/network.md#reach.
namespace desktop::network {

// The hosts a program may reach on the internet, where it was given `network:internet/<host>` uses
// and not all of it, and the addresses they had when it looked them up, which are where it may
// connect. Every connection the program makes to the service shares one. See
// services/network.md#hosts.
class Hosts {
public:
  // As many addresses as are remembered, past which the one found longest ago is forgotten.
  static constexpr size_t kMostAddresses = 4096;

  // `hosts`, as isHost (<network/hosts.h>) has them; any other is left out.
  explicit Hosts(const std::vector<std::string> &hosts);

  // Whether the program may look `name` up, in lower case and without a last dot.
  bool mayLookUp(std::string_view name) const;

  // One of them had `address` as the program looked it up.
  void found(const Address &address);

  // Whether `address` is one of them.
  bool holds(const Address &address) const;

private:
  std::vector<std::string> names_;
  std::vector<Address> numeric_;
  std::deque<Address> found_;
};

// What one connection to the service may reach, as the Loader described its program in
// Provider.connect.
struct Reach {
  // The program, as the Loader named it, for the log.
  std::string application;
  // The sandbox it runs in, empty for none: loopback reaches only the same one.
  std::string sandbox;
  // `network:internet` and `network:local`.
  bool internet = false;
  bool local = false;
  // `network:tunnel`, which lets it provide one.
  bool tunnel = false;
  // `network:providers`, which lets it see how the programs that provide tunnels are doing.
  bool providers = false;
  // `network:guests`, which lets programs in other sandboxes with `network:local` connect to its
  // listeners on this machine, as VmWorker listens for Linux's servers.
  bool guests = false;
  // Which running program it is, or zero for the Loader's own connections: every connection a
  // program makes has the same one, and no other program's has.
  uint64_t session = 0;
  // `network:internet/<host>`, which lets it reach those hosts without `internet`, or null.
  std::shared_ptr<Hosts> hosts;
};

// What the service knows of where an address is asked about: this machine's addresses on every
// interface, every prefix a device interface is on, and whether a tunnel carries the address by a
// route for particular networks (RouteTable::Route::specific).
struct Surroundings {
  std::vector<Address> own;
  std::vector<Prefix> onLink;
  bool tunneled = false;
};

// Where an address leads, as reach is granted.
enum class Destination {
  // This machine: loopback, the unspecified address and every interface's own addresses, which
  // lwIP delivers through loopback.
  kHost,
  // The local network: private, shared, link-local, unique local and site-local ranges,
  // multicast and broadcast, every on-link prefix, and the networks a tunnel has specific routes
  // for.
  kLocal,
  // Anywhere else, including through a tunnel that carries everything.
  kInternet,
};

Destination classify(const Address &address, const Surroundings &surroundings);

// Whether a socket may be bound to `address` without network:local: a loopback address, 127.0.0.0/8
// or ::1. The unspecified address and the interfaces' own are reachable from the network.
bool isLoopback(const Address &address);

// Whether `reach` covers `address`, which leads to `destination`. This machine is checked by
// sandbox.
bool reaches(const Reach &reach, Destination destination, const Address &address);

// The scope a destination needs, for the log.
const char *scopeFor(Destination destination);
} // namespace desktop::network
