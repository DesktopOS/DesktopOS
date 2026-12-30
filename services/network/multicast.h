/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Multicast DNS over lwIP
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include "localnames.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <cstdint>
#include <functional>
#include <lwip/ip_addr.h>
#include <set>
#include <string>
#include <vector>

struct udp_pcb;
struct pbuf;

namespace desktop::network {
class Stack;

// Local names (localnames.h) on the links the device interfaces are on: their messages through
// lwIP, the interfaces' addresses, and the time. No tunnel carries any of it. Runs on the stack's
// executor. See services/network.md#local-names.
class Multicast {
public:
  // The name to answer for, or empty for none.
  using HostName = std::function<std::string()>;

  Multicast(Stack &stack, HostName hostName);
  ~Multicast();
  Multicast(const Multicast &) = delete;
  Multicast &operator=(const Multicast &) = delete;

  // Do what is due, and follow the interfaces and the host name, for as long as the service runs.
  base::Task run();
  base::Task follow();

  // The name other machines find this one by, without ".local", or empty while there is none.
  const std::string &hostName() const { return names_.hostName(); }

  // The addresses of a name ending in ".local", as the machines on the links say. `exists` is set
  // when one of them has the name. kNotFound when none does or it has no address of those
  // families, which takes a few seconds to be sure of.
  base::Async<SystemCallError> find(std::string name, bool ipv4, bool ipv6,
                                    std::vector<ip_addr_t> &addresses, bool &exists);

  // As LocalNames has them.
  uint64_t announce(const std::string &type, uint16_t port);
  void withdraw(uint64_t announced);
  void watch(const std::string &type);
  void unwatch(const std::string &type);
  std::vector<LocalNames::Service> services(const std::string &type) const {
    return names_.services(type);
  }
  uint64_t generation() const { return names_.generation(); }

  // Notified when the generation advances.
  base::Waiters &changes() { return changes_; }

private:
  static void received(void *state, udp_pcb *pcb, pbuf *packet, const ip_addr_t *source,
                       uint16_t port);
  void send(const LocalNames::Outgoing &sent);

  // Joins the groups on interfaces that are new, and tells the names which links there are.
  void refresh();

  // Does what is due and sets the timer for what comes next. After every call into the names.
  void turn();

  Stack &stack_;
  HostName wanted_;
  LocalNames names_;
  base::Timer timer_;
  base::Waiters changes_;
  uint64_t generation_ = 0;
  udp_pcb *pcb_ = nullptr;

  // lwIP's numbers for the interfaces the groups are joined on.
  std::set<uint8_t> joined_;

  // The host name as Network.configuration last gave it.
  std::string reported_;
};
} // namespace desktop::network
