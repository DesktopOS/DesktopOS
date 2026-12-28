/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Whose connections are answered
 *   SSH Server
 **********************************************************/
#pragma once
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct sockaddr;

// What the SSH server decides itself about who connects to it: from where, how soon after failing,
// and what a client has to sign to log in. Kept apart from its sockets and the programs it starts,
// so the rules are tested on the build machine. See services/ssh.md#who-may-connect.
namespace desktop::ssh {

// An IPv4 address, in the first four bytes, or an IPv6 one.
struct Address {
  bool six = false;
  std::array<uint8_t, 16> bytes{};

  // Nothing for a socket address of another family.
  static std::optional<Address> of(const sockaddr *address);

  std::string text() const;
  bool loopback() const;

  // Whether the first `prefix` bits are `other`'s.
  bool shares(const Address &other, unsigned prefix) const;

  bool operator==(const Address &) const = default;
};

// One address of an interface, as the network service names it, such as "ethernet/0" or
// "tunnel/0", and the bits its network's addresses share.
struct InterfaceAddress {
  std::string name;
  Address address;
  unsigned prefix = 0;
};

enum class Refusal {
  None,

  // It is this computer connecting to itself.
  Itself,

  // It did not come through a VPN, where only those may.
  NotTunnel,
};

// Whether a connection from `peer` to `local`, one of this computer's `addresses`, is refused,
// where `tunnels` says only VPNs' are not.
//
// One to a tunnel's address from a network this computer is on came around the tunnel, since an
// address is answered at whatever interface asks for it.
Refusal refusal(const Address &peer, const Address &local,
                const std::vector<InterfaceAddress> &addresses, bool tunnels);

// How long an address has to wait after connections from it that nobody logged in with. An IPv6
// address stands for its /64, any of which one computer can take.
class Failures {
public:
  using Clock = std::chrono::steady_clock;

  // The failures that cost nothing, the longest wait, how long one is remembered, and the most
  // addresses remembered.
  static constexpr unsigned kForgiven = 3;
  static constexpr auto kLongest = std::chrono::seconds(60);
  static constexpr auto kRemembered = std::chrono::minutes(10);
  static constexpr size_t kMostAddresses = 256;

  // How long the next connection from `address` waits before it is answered.
  std::chrono::seconds wait(const Address &address, Clock::time_point now) const;

  void failed(const Address &address, Clock::time_point now);
  void succeeded(const Address &address);

private:
  struct Failing {
    Address address;
    unsigned count = 0;
    Clock::time_point last;
  };

  std::vector<Failing> failing_;
};

// What a client signed to log in, checked against what the server knows of the connection. The
// program that read it from the client may be under a stranger's control, so the server believes
// none of it: `data` has to be a request to log in (RFC 4252 section 7) in the connection
// `session`, with `key` and `algorithm`, and to `host` where it names a host's key. The user name
// it asks for, or nothing if it is not that.
std::optional<std::string> readLogin(std::span<const uint8_t> data,
                                     std::span<const uint8_t> session, std::span<const uint8_t> key,
                                     std::string_view algorithm, std::span<const uint8_t> host);

// `text` as one line of the log holds it: printable, and at most `longest` bytes.
std::string logged(std::string_view text, size_t longest = 256);
} // namespace desktop::ssh
