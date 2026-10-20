/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The DNS resolver
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/system/systemcall.h>
#include <cstdint>
#include <functional>
#include <lwip/ip_addr.h>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace desktop::network {
class Stack;

// A DNS server to ask: an address and the port it answers on.
struct DnsServer {
  ip_addr_t address{};
  uint16_t port = 53;

  bool operator==(const DnsServer &other) const {
    return ip_addr_cmp(&address, &other.address) && port == other.port;
  }
};

// Parses "192.0.2.1", "192.0.2.1:5353", "2001:db8::1" or "[2001:db8::1]:5353". False if it is
// none of those.
bool parseDnsServer(const std::string &text, DnsServer &server);

// Looks names up for every program, through the servers `servers` lists, and remembers the answers
// for as long as their records allow. Runs on the stack's executor. See
// services/network.md#name-resolution.
class Resolver {
public:
  using Servers = std::function<std::vector<DnsServer>()>;

  Resolver(Stack &stack, Servers servers);
  ~Resolver();
  Resolver(const Resolver &) = delete;
  Resolver &operator=(const Resolver &) = delete;

  struct Found {
    // The name the addresses belong to, after any aliases.
    std::string canonicalName;
    // In the order a program should try them.
    std::vector<ip_addr_t> addresses;
  };

  // A host name's IPv4 addresses, IPv6 addresses or both. kNotFound when the name does not exist
  // or has no address of those families, kInvalid when it cannot be a name, kNotReady when there
  // is no server to ask, kTimedOut when no server answered and kUnexpected when every server that
  // answered failed. Without `mayAsk`, only what needs no server is answered, a numeric address or
  // localhost, and anything else fails with kAccessDenied, since a question carries what it names
  // to whoever answers for the name.
  base::Async<SystemCallError> resolve(std::string name, bool ipv4, bool ipv6, Found &found,
                                       bool mayAsk = true);

  // The name an address's reverse record gives, with the same failures; without `mayAsk`, only a
  // loopback address's.
  base::Async<SystemCallError> resolveAddress(ip_addr_t address, std::string &name,
                                              bool mayAsk = true);

  // How many questions the cache holds answers for; for tests and counters.
  size_t cached() const { return cache_.size(); }

  // One question's answer and the coroutines waiting for it. Public for the receive callback.
  struct Question;
  struct Attempt;

private:
  using Key = std::pair<std::string, uint16_t>;

  // The answer to one question, from the cache, joined to one already being asked, or asked now.
  base::Async<std::shared_ptr<Question>> ask(const std::string &name, uint16_t type);
  base::Task askServers(std::shared_ptr<Question> question);
  // Asks one server once. An answer, including one saying the name does not exist, is recorded in
  // the question; a failure leaves the question as it was.
  enum class Outcome { kAnswered, kNoReply, kFailed };
  base::Async<Outcome> attempt(Question &question, const DnsServer &server, uint64_t timeout,
                               bool extended);

  // Drops expired answers, and everything when the servers changed since the cache was filled.
  void prune(const std::vector<DnsServer> &servers);

  Stack &stack_;
  Servers servers_;
  std::vector<DnsServer> cachedFor_;
  std::map<Key, std::shared_ptr<Question>> cache_;
  size_t asking_ = 0;
};
} // namespace desktop::network
