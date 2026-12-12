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
#include <network/address.h>
#include <string>
#include <vector>

// What a program may reach through the network service, and where an address leads. Kept free of
// lwIP so the host test can check the classification. See services/network.md#reach.
namespace desktop::network {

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
  // listeners on this machine, as the Machines service's monitor listens for Linux's servers.
  bool guests = false;
  // Which running program it is, or zero for the Loader's own connections: every connection a
  // program makes has the same one, and no other program's has.
  uint64_t session = 0;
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

// Whether `reach` covers a destination other than this machine, which is checked by sandbox.
bool reaches(const Reach &reach, Destination destination);

// The scope a destination needs, for the log.
const char *scopeFor(Destination destination);
} // namespace desktop::network
