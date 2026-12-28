/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Whose connections are answered
 *   SSH Server
 **********************************************************/
#include "guard.h"
#include "../keys/wire.h"
#include <algorithm>
#include <arpa/inet.h>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>

namespace desktop::ssh {
namespace {
constexpr uint8_t kLoginRequest = 50;
constexpr std::string_view kService = "ssh-connection";
constexpr std::string_view kMethod = "publickey";
constexpr std::string_view kBoundMethod = "publickey-hostbound-v00@openssh.com";

// How an RSA key signs with SHA-1.
constexpr std::string_view kWeakAlgorithm = "ssh-rsa";

// The address a computer's failures are counted under.
Address counted(Address address) {
  if (address.six) {
    std::fill(address.bytes.begin() + 8, address.bytes.end(), uint8_t{0});
  }
  return address;
}

bool isTunnel(const InterfaceAddress &interface) { return interface.name.starts_with("tunnel/"); }
} // namespace

std::optional<Address> Address::of(const sockaddr *address) {
  Address read;
  if (address->sa_family == AF_INET) {
    memcpy(read.bytes.data(), &reinterpret_cast<const sockaddr_in *>(address)->sin_addr, 4);
    return read;
  }
  if (address->sa_family == AF_INET6) {
    read.six = true;
    memcpy(read.bytes.data(), &reinterpret_cast<const sockaddr_in6 *>(address)->sin6_addr, 16);
    return read;
  }
  return std::nullopt;
}

std::string Address::text() const {
  char text[INET6_ADDRSTRLEN] = {};
  (void)inet_ntop(six ? AF_INET6 : AF_INET, bytes.data(), text, sizeof(text));
  return text;
}

bool Address::loopback() const {
  if (!six) {
    return bytes[0] == 127;
  }
  Address own;
  own.six = true;
  own.bytes[15] = 1;
  return *this == own;
}

bool Address::shares(const Address &other, unsigned prefix) const {
  if (six != other.six) {
    return false;
  }
  for (unsigned bit = 0; bit < std::min(prefix, six ? 128u : 32u); ++bit) {
    if ((bytes[bit / 8] ^ other.bytes[bit / 8]) & (0x80 >> (bit % 8))) {
      return false;
    }
  }
  return true;
}

Refusal refusal(const Address &peer, const Address &local,
                const std::vector<InterfaceAddress> &addresses, bool tunnels) {
  if (peer.loopback() || (peer == local) ||
      std::ranges::any_of(addresses, [&](const auto &own) { return own.address == peer; })) {
    return Refusal::Itself;
  }
  if (!tunnels) {
    return Refusal::None;
  }
  auto through = std::ranges::any_of(
      addresses, [&](const auto &own) { return isTunnel(own) && (own.address == local); });
  auto around = std::ranges::any_of(addresses, [&](const auto &own) {
    return !isTunnel(own) && own.address.shares(peer, own.prefix);
  });
  return (through && !around) ? Refusal::None : Refusal::NotTunnel;
}

std::chrono::seconds Failures::wait(const Address &address, Clock::time_point now) const {
  auto found = std::ranges::find(failing_, counted(address), &Failing::address);
  if ((found == failing_.end()) || (now - found->last >= kRemembered) ||
      (found->count <= kForgiven)) {
    return std::chrono::seconds(0);
  }
  auto doubled = std::min(found->count - kForgiven - 1, 6u);
  return std::min<std::chrono::seconds>(std::chrono::seconds(1u << doubled), kLongest);
}

void Failures::failed(const Address &address, Clock::time_point now) {
  std::erase_if(failing_, [&](const auto &each) { return now - each.last >= kRemembered; });
  auto found = std::ranges::find(failing_, counted(address), &Failing::address);
  if (found != failing_.end()) {
    ++found->count;
    found->last = now;
    return;
  }
  if (failing_.size() >= kMostAddresses) {
    failing_.erase(std::ranges::min_element(failing_, {}, &Failing::last));
  }
  failing_.push_back({counted(address), 1, now});
}

void Failures::succeeded(const Address &address) {
  std::erase_if(failing_, [&](const auto &each) { return each.address == counted(address); });
}

std::optional<std::string> readLogin(std::span<const uint8_t> data,
                                     std::span<const uint8_t> session, std::span<const uint8_t> key,
                                     std::string_view algorithm, std::span<const uint8_t> host) {
  keys::Reader reader(data);
  std::span<const uint8_t> signedSession;
  std::span<const uint8_t> signedKey;
  std::string_view user;
  std::string_view service;
  std::string_view method;
  std::string_view signedAlgorithm;
  uint8_t request = 0;
  auto hasSignature = false;
  if (session.empty() || (algorithm == kWeakAlgorithm) || !reader.string(signedSession) ||
      !std::ranges::equal(signedSession, session) || !reader.byte(request) ||
      (request != kLoginRequest) || !reader.text(user) || !reader.text(service) ||
      (service != kService) || !reader.text(method) || !reader.boolean(hasSignature) ||
      !hasSignature || !reader.text(signedAlgorithm) || (signedAlgorithm != algorithm) ||
      !reader.string(signedKey) || !std::ranges::equal(signedKey, key)) {
    return std::nullopt;
  }
  if (method == kBoundMethod) {
    std::span<const uint8_t> signedHost;
    if (!reader.string(signedHost) || !std::ranges::equal(signedHost, host)) {
      return std::nullopt;
    }
  } else if (method != kMethod) {
    return std::nullopt;
  }
  if (!reader.done()) {
    return std::nullopt;
  }
  return std::string(user);
}

std::string logged(std::string_view text, size_t longest) {
  std::string line(text.substr(0, longest));
  for (auto &character : line) {
    if ((character < 0x20) || (character > 0x7e)) {
      character = '?';
    }
  }
  return line;
}
} // namespace desktop::ssh
