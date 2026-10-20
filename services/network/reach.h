/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Network reach
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <array>
#include <cstdint>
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
};

// An IPv4 or IPv6 address, most significant byte first; IPv4 uses the first four bytes.
struct Address {
  bool ipv6 = false;
  std::array<uint8_t, 16> bytes{};

  bool operator==(const Address &) const = default;
};

// An address and how many of its leading bits a prefix keeps.
struct Prefix {
  Address address;
  unsigned length = 0;
};

// What the service knows of where it is: this machine's addresses on every interface, and every
// prefix an interface is on.
struct Surroundings {
  std::vector<Address> own;
  std::vector<Prefix> onLink;
};

// Where an address leads, as reach is granted.
enum class Destination {
  // This machine: loopback, the unspecified address and every interface's own addresses, which
  // lwIP delivers through loopback.
  kHost,
  // The local network: private, shared, link-local, unique local and site-local ranges,
  // multicast and broadcast, and every on-link prefix.
  kLocal,
  // Anywhere else.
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
