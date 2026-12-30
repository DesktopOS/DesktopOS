/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The DNS resolver
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include "reach.h"
#include <base/async.h>
#include <base/executor.h>
#include <base/system/systemcall.h>
#include <cstdint>
#include <functional>
#include <lwip/ip_addr.h>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace desktop::network {
class Multicast;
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

// What a tunnel's provider says of names (TunnelConfiguration in <network/tunnel.h>). Every domain
// is as normalizeName leaves it.
struct TunnelNames {
  std::vector<DnsServer> servers;
  // The domains whose names the servers are asked about, or none for every name.
  std::vector<std::string> domains;
  // The domains a name without a dot is looked up in.
  std::vector<std::string> search;

  bool operator==(const TunnelNames &) const = default;
};

// Whom to ask about which names, as the interfaces are now.
struct NameServers {
  // The device interfaces' servers, in the order to ask them.
  std::vector<DnsServer> devices;
  // What the tunnels say, oldest first. Each is replaced whole, so two lists of the same ones are
  // equal.
  std::vector<std::shared_ptr<const TunnelNames>> tunnels;

  bool operator==(const NameServers &) const = default;

  // The servers to ask about `name`: those of the tunnel with the longest domain it is in, then
  // those of a tunnel that answers for every name, then the devices'. `outside` is for a program no
  // tunnel applies to. `joined` is set to whether a tunnel's domain decided it.
  const std::vector<DnsServer> &serversFor(const std::string &name, bool outside,
                                           bool *joined = nullptr) const;

  // The tunnels' search domains, in order.
  std::vector<std::string> search() const;
};

// Who asks about a name.
struct Asker {
  // What it may reach (services/network.md#reach). A question carries the name it is about to
  // whoever answers for it, so only a program with `internet` may ask about any name. One with
  // `local` may ask about names in a tunnel's domains, whose networks it reaches.
  bool internet = true;
  bool local = true;
  // It provides a tunnel, so neither what the tunnels say of names nor their routes apply to what
  // it asks: the answer may be what it needs for its tunnel to work.
  bool outside = false;
  // Without `internet`, the hosts of it the program may reach and so ask about, or null for none.
  // They are told the addresses found for them.
  std::shared_ptr<Hosts> hosts;
};

// Looks names up for every program, through the servers `servers` gives, and remembers the answers
// for as long as their records allow. A name ending in ".local" is asked of the machines on the
// links first, through `multicast`. The host name `hostName` gives is this machine, and is answered
// without a server. Runs on the stack's executor. See services/network.md#name-resolution.
class Resolver {
public:
  using Servers = std::function<NameServers()>;
  // The system's host name, or empty for none (services/network.md#the-host-name).
  using HostName = std::function<std::string()>;

  Resolver(Stack &stack, Multicast &multicast, Servers servers, HostName hostName);
  ~Resolver();
  Resolver(const Resolver &) = delete;
  Resolver &operator=(const Resolver &) = delete;

  struct Found {
    // The name the addresses belong to, after any aliases.
    std::string canonicalName;
    // In the order a program should try them.
    std::vector<ip_addr_t> addresses;
  };

  // A host name's IPv4 addresses, IPv6 addresses or both. One without a dot is looked up in the
  // tunnels' search domains before it is looked up as it is. kNotFound when the name does not exist
  // or has no address of those families, kInvalid when it cannot be a name, kNotReady when there is
  // no server to ask, kTimedOut when no server answered and kUnexpected when every server that
  // answered failed. A numeric address, localhost and the host name need no server and are answered
  // for any asker. kAccessDenied when it may ask about nothing the name stands for.
  base::Async<SystemCallError> resolve(std::string name, bool ipv4, bool ipv6, Found &found,
                                       Asker asker = {});

  // The name an address's reverse record gives, with the same failures. Loopback addresses, named
  // localhost, and this machine's own, named for the host name, need no server.
  base::Async<SystemCallError> resolveAddress(ip_addr_t address, std::string &name,
                                              Asker asker = {});

  // How many questions the cache holds answers for; for tests and counters.
  size_t cached() const { return cache_.size(); }

  // One question's answer and the coroutines waiting for it. Public for the receive callback.
  struct Question;
  struct Attempt;
  struct Race;

private:
  // A name, a record type, and whether a program outside the tunnels asks.
  using Key = std::tuple<std::string, uint16_t, bool>;

  bool mayAsk(const std::string &name, const Asker &asker) const;
  bool mayAskServers(const std::string &name, const Asker &asker) const;
  // The answer to one question, from the cache, joined to one already being asked, or asked now.
  base::Async<std::shared_ptr<Question>> ask(const std::string &name, uint16_t type, bool outside);
  // The addresses of exactly `name`, which is normalized, with resolve's failures. `exists` is set
  // when a server has the name, whether or not with addresses of those families.
  base::Async<SystemCallError> lookUp(std::string name, bool ipv4, bool ipv6, bool outside,
                                      Found &found, bool &exists);
  // The same, of the machines on the links as well for a name they may have, whichever has it
  // first.
  base::Async<SystemCallError> lookUpAnywhere(std::string name, bool ipv4, bool ipv6, Asker asker,
                                              Found &found, bool &exists);
  base::Task askLinks(std::shared_ptr<Race> race, std::string name, bool ipv4, bool ipv6);
  base::Task askServersToo(std::shared_ptr<Race> race, std::string name, bool ipv4, bool ipv6,
                           bool outside);
  base::Task askServers(std::shared_ptr<Question> question);
  // Asks one server once. An answer, including one saying the name does not exist, is recorded in
  // the question; a failure leaves the question as it was.
  enum class Outcome { kAnswered, kNoReply, kFailed };
  base::Async<Outcome> attempt(Question &question, const DnsServer &server, uint64_t timeout,
                               bool extended);

  // Drops expired answers, and everything when the servers changed since the cache was filled.
  void prune(const NameServers &servers);

  Stack &stack_;
  Multicast &multicast_;
  Servers servers_;
  HostName hostName_;
  NameServers cachedFor_;
  std::map<Key, std::shared_ptr<Question>> cache_;
  size_t asking_ = 0;
};
} // namespace desktop::network
