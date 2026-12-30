/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Multicast DNS over lwIP
 *   Desktop Network Service
 **********************************************************/
#include "multicast.h"

#include "addresses.h"
#include "interface.h"
#include "stack.h"

#include <algorithm>
#include <base/log.h>
#include <chrono>
#include <lwip/igmp.h>
#include <lwip/ip.h>
#include <lwip/mld6.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/udp.h>
#include <memory>

namespace desktop::network {
namespace {
// Every multicast DNS message has it, so that one relayed from elsewhere can be told (RFC 6762,
// 11).
constexpr uint8_t kHops = 255;

const ip_addr_t kGroupIpv4 = IPADDR4_INIT_BYTES(224, 0, 0, 251);
const ip_addr_t kGroupIpv6 = IPADDR6_INIT_HOST(0xff020000, 0, 0, 0xfb);

LocalNames::Time now() {
  return static_cast<LocalNames::Time>(std::chrono::duration_cast<std::chrono::microseconds>(
                                           base::MonotonicClock::now().time_since_epoch())
                                           .count());
}

// The group as an interface joins it and sends to it, which for IPv6 names the link.
ip_addr_t groupOn(bool ipv6, netif *netif) {
  auto group = ipv6 ? kGroupIpv6 : kGroupIpv4;
  if (ipv6) {
    ip6_addr_assign_zone(ip_2_ip6(&group), IP6_MULTICAST, netif);
  }
  return group;
}
} // namespace

Multicast::Multicast(Stack &stack, HostName hostName)
    : stack_(stack), wanted_(std::move(hostName)),
      names_([this](const LocalNames::Outgoing &sent) { send(sent); },
             [] { return static_cast<uint32_t>(desktopLwipRandom()); }),
      timer_(base::Timer::create()), changes_(stack.executor()) {
  // Without SO_REUSEADDR, so the port is this service's: a program that shared it would take the
  // replies sent to this machine alone.
  pcb_ = udp_new_ip_type(IPADDR_TYPE_ANY);
  if (!pcb_ || (udp_bind(pcb_, IP_ANY_TYPE, LocalNames::kPort) != ERR_OK)) {
    base::logWarning("Port %u could not be had, so names on the local network are not found.",
                     LocalNames::kPort);
    if (pcb_) {
      udp_remove(pcb_);
      pcb_ = nullptr;
    }
    return;
  }
  pcb_->ttl = kHops;
  udp_set_multicast_ttl(pcb_, kHops);
  udp_recv(pcb_, received, this);
}

Multicast::~Multicast() {
  if (pcb_) {
    udp_remove(pcb_);
  }
}

base::Task Multicast::run() {
  for (;;) {
    turn();
    (void)co_await base::Awaitable(stack_.executor(), timer_.handle());
  }
}

base::Task Multicast::follow() {
  for (;;) {
    refresh();
    co_await stack_.changes();
  }
}

void Multicast::refresh() {
  if (!pcb_) {
    return;
  }

  std::vector<LocalNames::Link> links;
  std::set<uint8_t> present;
  netif *each = nullptr;
  NETIF_FOREACH(each) {
    if (!interfaceOf(each)) {
      continue;
    }

    // lwIP leaves them with the interface.
    auto index = netif_get_index(each);
    present.insert(index);
    if (joined_.insert(index).second) {
      auto ipv4 = groupOn(false, each);
      auto ipv6 = groupOn(true, each);
      if ((igmp_joingroup_netif(each, ip_2_ip4(&ipv4)) != ERR_OK) ||
          (mld6_joingroup_netif(each, ip_2_ip6(&ipv6)) != ERR_OK)) {
        base::logWarning("%s could not join the multicast DNS group.",
                         interfaceOf(each)->name().c_str());
      }
      stack_.poke();
    }

    if (!netif_is_up(each) || !netif_is_link_up(each)) {
      continue;
    }
    LocalNames::Link link{index, {}};
    if (const auto *address = netif_ip4_addr(each); !ip4_addr_isany(address)) {
      link.addresses.push_back(addressOf(*address));
    }
    for (int slot = 0; slot < LWIP_IPV6_NUM_ADDRESSES; ++slot) {
      if (ip6_addr_isvalid(netif_ip6_addr_state(each, slot))) {
        link.addresses.push_back(addressOf(*netif_ip6_addr(each, slot)));
      }
    }
    links.push_back(std::move(link));
  }
  joined_ = std::move(present);

  names_.setLinks(std::move(links), now());
  names_.setHostName(wanted_(), now());
  turn();
}

void Multicast::turn() {
  auto at = now();
  auto next = names_.run(at);
  if (next == LocalNames::kNever) {
    timer_.set(base::kForever);
  } else {
    timer_.setAfter(std::chrono::microseconds(next - std::min(at, next)));
  }

  if (generation_ != names_.generation()) {
    generation_ = names_.generation();
    changes_.notify();
  }
  if (reported_ != hostName()) {
    reported_ = hostName();
    if (auto wanted = wanted_(); !reported_.empty() && (reported_ != wanted)) {
      base::logWarning("Another machine on the local network is named %s, so this one is %s there.",
                       wanted.c_str(), reported_.c_str());
    }
    stack_.changed();
  }
}

void Multicast::received(void *state, udp_pcb *, pbuf *packet, const ip_addr_t *source,
                         uint16_t port) {
  auto &self = *static_cast<Multicast *>(state);
  auto *netif = ip_current_input_netif();

  // Only what a machine on the link sent, which anything sent to the group is. What was sent to
  // this machine alone may have come from anywhere.
  if (interfaceOf(netif) &&
      (ip_addr_ismulticast(ip_current_dest_addr()) || isOnLink(*netif, *source))) {
    std::vector<uint8_t> bytes(packet->tot_len);
    pbuf_copy_partial(packet, bytes.data(), packet->tot_len, 0);
    self.names_.received(netif_get_index(netif), {addressOf(*source), port}, bytes, now());
    self.turn();
  }
  pbuf_free(packet);
}

void Multicast::send(const LocalNames::Outgoing &sent) {
  auto *netif = netif_get_by_index(static_cast<uint8_t>(sent.link));
  if (!pcb_ || !netif || (sent.bytes.size() > 0xffff)) {
    return;
  }

  auto to = groupOn(sent.ipv6, netif);
  auto port = LocalNames::kPort;
  if (sent.to) {
    to = lwipAddress(sent.to->address);
    port = sent.to->port;
    if (sent.ipv6) {
      ip6_addr_assign_zone(ip_2_ip6(&to), IP6_UNICAST, netif);
    }
  }

  auto *packet = pbuf_alloc(PBUF_TRANSPORT, static_cast<u16_t>(sent.bytes.size()), PBUF_RAM);
  if (!packet) {
    return;
  }
  pbuf_take(packet, sent.bytes.data(), static_cast<u16_t>(sent.bytes.size()));
  // One lost is asked for or said again.
  (void)udp_sendto_if(pcb_, packet, &to, port, netif);
  pbuf_free(packet);
}

base::Async<SystemCallError> Multicast::find(std::string name, bool ipv4, bool ipv6,
                                             std::vector<ip_addr_t> &addresses, bool &exists) {
  // Kept by what the names call, which may be after this has been destroyed with its caller.
  struct Answer {
    explicit Answer(base::Executor &executor) : done(executor) {}
    base::Waiters done;
    bool finished = false;
    bool exists = false;
    std::vector<Address> addresses;
  };
  auto answer = std::make_shared<Answer>(stack_.executor());
  names_.find(name, ipv4, ipv6, now(), [answer](bool exists, const std::vector<Address> &found) {
    answer->finished = true;
    answer->exists = exists;
    answer->addresses = found;
    answer->done.notify();
  });
  turn();
  while (!answer->finished) {
    co_await answer->done;
  }

  exists = answer->exists;
  for (const auto &address : answer->addresses) {
    addresses.push_back(lwipAddress(address));
  }
  co_return addresses.empty() ? SystemCallError::kNotFound : SystemCallError::kSuccess;
}

uint64_t Multicast::announce(const std::string &type, uint16_t port) {
  auto number = names_.announce(type, port, now());
  turn();
  return number;
}

void Multicast::withdraw(uint64_t announced) {
  names_.withdraw(announced, now());
  turn();
}

void Multicast::watch(const std::string &type) {
  names_.watch(type, now());
  turn();
}

void Multicast::unwatch(const std::string &type) {
  names_.unwatch(type, now());
  turn();
}
} // namespace desktop::network
