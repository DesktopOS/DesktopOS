/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   One network interface
 *   Desktop Network Service
 **********************************************************/
#include "interface.h"
#include "acknowledgments.h"
#include "addresses.h"
#include "tunnel.h"

#include <algorithm>
#include <base/log.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <lwip/dhcp.h>
#include <lwip/etharp.h>
#include <lwip/ethip6.h>
#include <lwip/ip.h>
#include <lwip/nd6.h>
#include <lwip/priv/nd6_priv.h>
#include <lwip/prot/dhcp.h>
#include <lwip/timeouts.h>
#include <netif/ethernet.h>
#include <span>
#include <utility>

namespace desktop::network {
namespace {
// Counts a coroutine of an interface as running, so the interface is not destroyed under it.
struct Running {
  explicit Running(uint32_t &count) : count(count) { ++count; }
  ~Running() { --count; }
  uint32_t &count;
};

// At most this many DNS servers are kept from one lease, and as many from router advertisements.
constexpr size_t kMaxDnsServers = 3;

// The longest lwIP timeout armed for an advertised server's expiry; a longer lifetime rearms it.
constexpr uint64_t kLongestDnsWait = 86'400'000'000;

// How long an interface goes without a transmit buffer before it says so, in microseconds: the
// ethernet class's kStallAfter (drivers/ethernet.md#stalls).
constexpr uint64_t kStarvedWarning = 5'000'000;

uint64_t microseconds() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return uint64_t(now.tv_sec) * 1'000'000 + uint64_t(now.tv_nsec) / 1000;
}

unsigned prefixLength(const ip4_addr_t &mask) { return __builtin_popcount(mask.addr); }

std::string text(const ip4_addr_t &address) {
  char buffer[IP4ADDR_STRLEN_MAX];
  return ip4addr_ntoa_r(&address, buffer, sizeof(buffer)) ? buffer : "?";
}
} // namespace

bool Configuration::operator==(const Configuration &other) const {
  return enabled == other.enabled && dhcp == other.dhcp && ip4_addr_cmp(&address, &other.address) &&
         ip4_addr_cmp(&netmask, &other.netmask) && ip4_addr_cmp(&gateway, &other.gateway) &&
         dns == other.dns && hostName == other.hostName;
}

Interface::Interface(Stack &stack, std::string name, base::Channel channel, Lookup lookup)
    : stack_(stack), name_(std::move(name)), lookup_(std::move(lookup)),
      transport_(stack.executor(), std::move(channel), rpc::Ethernet::kInterfaceId),
      device_(transport_) {
  transport_.start();
}

Interface::~Interface() { retire(); }

base::Task Interface::run() {
  Running running(running_);

  auto described = co_await device_.infoRequest().send();
  if (!described.ok() || described.results().getAddress().size() != sizeof(address_)) {
    base::logWarning("%s could not be described (%ld).", name_.c_str(),
                     static_cast<long>(described.status()));
    stop();
    co_return;
  }

  memcpy(address_, described.results().getAddress().begin(), sizeof(address_));
  mtu_ = described.results().getMtu();
  maxFrame_ = described.results().getMaxFrame();
  headroom_ = described.results().getHeadroom();
  wireless_ = described.results().getMedium() == ::Ethernet::Medium::WIRELESS;
  described_ = true;

  auto configuration = lookup_(address_);
  if (!configuration.enabled) {
    base::logInfo("%s is disabled in the network settings.", name_.c_str());
    disable();
    co_return;
  }

  auto opened = co_await device_.openRequest().send();
  if (!opened.ok()) {
    base::logWarning("%s's frames could not be claimed (%ld).", name_.c_str(),
                     static_cast<long>(opened.status()));
    stop();
    co_return;
  }

  auto results = opened.results();
  stride_ = results.getStride();
  bufferSize_ = results.getBufferSize();
  receiveBuffers_ = results.getReceiveBuffers();
  transmitBuffers_ = results.getTransmitBuffers();
  // Mapping the pool fails unless the pages cover every buffer.
  auto size = size_t{stride_} * (receiveBuffers_ + transmitBuffers_);
  if (!receiveBuffers_ || !transmitBuffers_ || bufferSize_ > stride_ ||
      headroom_ + maxFrame_ > bufferSize_ || maxFrame_ > 0xffff) {
    base::logWarning("%s's frame pool is inconsistent.", name_.c_str());
    stop();
    co_return;
  }

  try {
    pages_ = base::Pageset(opened.handles.pages.release());
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
    pool_ = reinterpret_cast<uint8_t *>(mapping_.map(pages_, size, MemoryPermissions::kReadWrite,
                                                     MemoryCache::kWriteBack, 0, mapping_.start()));
  } catch (const std::exception &thrown) {
    base::logWarning("%s's frame pool could not be mapped: %s.", name_.c_str(), thrown.what());
    stop();
    co_return;
  }

  received_.resize(receiveBuffers_);

  if (!netif_add(&netif_, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, this, initialize,
                 ethernet_input)) {
    base::logWarning("lwIP refused %s.", name_.c_str());
    stop();
    co_return;
  }
  added_ = true;

  auto changed = [](netif *netif) { static_cast<Interface *>(netif->state)->statusChanged(); };
  netif_set_status_callback(&netif_, changed);
  netif_set_link_callback(&netif_, changed);
  netif_set_up(&netif_);

  // IPv6 needs no configuration: a link-local address from the hardware address, then whatever
  // prefixes routers advertise.
  netif_create_ip6_linklocal_address(&netif_, 1);
  netif_set_ip6_autoconfig_enabled(&netif_, 1);

  // Differs from any configuration that asks for DHCP, so apply starts it.
  configuration_.dhcp = false;
  apply(configuration);
  stack_.poke();
  stack_.changed();

  base::logInfo("%s is interface %c%c%u, address %02x:%02x:%02x:%02x:%02x:%02x.", name_.c_str(),
                netif_.name[0], netif_.name[1], netif_.num, address_[0], address_[1], address_[2],
                address_[3], address_[4], address_[5]);

  stack_.executor().spawn(acquire());
  stack_.executor().spawn(followLink());
  stack_.executor().spawn(receive());
}

void Interface::retire() {
  // Nothing more reaches the frame pool, not even the resets lwIP sends below as netif_remove ends
  // the interface's connections: the driver may already have taken the pool back.
  finished_ = true;
  sys_untimeout(expireDns, this);
  advertisedDns_.clear();
  if (added_) {
    added_ = false;
    dhcpRunning_ = false;
    dhcp_cleanup(&netif_);
    netif_remove(&netif_);
    stack_.chooseDefault();
    stack_.changed();
  }

  // Closing the channel is what tells the driver the frame path is free; see drivers/ethernet.md.
  transport_.close();
}

void Interface::apply(const Configuration &configuration) {
  if (!added_ || configuration == configuration_) {
    return;
  }

  // Before DHCP starts below, so its first message carries the name.
  auto renamed = configuration.hostName != hostName_;
  if (renamed) {
    hostName_ = configuration.hostName;
    netif_set_hostname(&netif_, hostName_.empty() ? nullptr : hostName_.c_str());
  }

  if (configuration.dhcp) {
    if (renamed && dhcpRunning_ && dhcp_supplied_address(&netif_)) {
      // Renewing the lease now tells the server the new name, rather than when the lease is next
      // renewed, which can be days later.
      dhcp_renew(&netif_);
    }
    if (!dhcpRunning_) {
      netif_set_addr(&netif_, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
      if (dhcp_start(&netif_) == ERR_OK) {
        dhcpRunning_ = true;
      } else {
        base::logWarning("DHCP could not start on %s.", name_.c_str());
      }
    }
  } else {
    if (dhcpRunning_) {
      dhcp_release_and_stop(&netif_);
      dhcpRunning_ = false;
    }
    netif_set_addr(&netif_, &configuration.address, &configuration.netmask, &configuration.gateway);
  }

  configuration_ = configuration;
  statusChanged();
  stack_.poke();
}

void Interface::disable() {
  disabled_ = true;
  retire();
}

void Interface::stop() {
  if (!finished_ && !disabled_) {
    base::logInfo("%s is no longer in use.", name_.c_str());
  }
  retire();
}

err_t Interface::initialize(netif *netif) {
  auto &self = *static_cast<Interface *>(netif->state);
  netif->hwaddr_len = sizeof(self.address_);
  memcpy(netif->hwaddr, self.address_, sizeof(self.address_));
  netif->mtu = static_cast<u16_t>(std::min<uint32_t>(self.mtu_, 0xffff));
  netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP |
                 NETIF_FLAG_MLD6;
  netif->name[0] = 'e';
  netif->name[1] = 'n';
  netif->output = etharp_output;
  netif->output_ip6 = ethip6_output;
  netif->linkoutput = linkOutput;
  return ERR_OK;
}

// Copies a frame into a transmit buffer already acquired, and queues it to be sent with whatever
// else this turn of the executor produces. With no buffer to hand the frame is refused, as a full
// transmit ring refuses one: TCP keeps what it was sending until Stack::resumeTcp, and anything
// else is lost.
err_t Interface::linkOutput(netif *netif, pbuf *packet) {
  auto &self = *static_cast<Interface *>(netif->state);
  if (!self.finished_ && self.mergeAcknowledgment(packet)) {
    return ERR_OK;
  }

  if (self.finished_ || self.stash_.empty() || packet->tot_len > self.maxFrame_) {
    ++self.counters_.sendDrops;
    if (!self.finished_ && self.stash_.empty()) {
      self.refused_ = true;
      self.starved();
    }
    return ERR_MEM;
  }

  auto buffer = self.stash_.back();
  self.stash_.pop_back();
  pbuf_copy_partial(packet, self.pool_ + size_t{buffer} * self.stride_ + self.headroom_,
                    packet->tot_len, 0);
  self.outgoing_.emplace_back(buffer, packet->tot_len);
  ++self.counters_.sentFrames;
  self.counters_.sentBytes += packet->tot_len;

  if (!self.flushing_) {
    self.stack_.executor().spawn(self.flushTransmit());
  }
  return ERR_OK;
}

// Puts a TCP acknowledgment in the place of one waiting to be sent that it supersedes, if there is
// one. See acknowledgments.h.
bool Interface::mergeAcknowledgment(const pbuf *packet) {
  std::span next(static_cast<const uint8_t *>(packet->payload), packet->len);
  if (outgoing_.empty() || packet->len != packet->tot_len || !isPlainAcknowledgment(next)) {
    return false;
  }

  for (auto waiting = outgoing_.rbegin(); waiting != outgoing_.rend(); ++waiting) {
    auto *frame = pool_ + size_t{waiting->first} * stride_ + headroom_;
    switch (supersedes(next, {frame, waiting->second})) {
    case Supersedes::kUnrelated:
      break;
    case Supersedes::kNo:
      return false;
    case Supersedes::kYes:
      memcpy(frame, next.data(), next.size());
      waiting->second = static_cast<uint32_t>(next.size());
      ++counters_.mergedAcknowledgments;
      return true;
    }
  }
  return false;
}

// No transmit buffer for a frame. A moment without one is a burst the device has yet to send; one
// lasting kStarvedWarning means the driver has stopped giving buffers back, said once, with what
// tells where the frames stopped: whether any still arrive, and whether the driver's replies are
// waiting unread here.
void Interface::starved() {
  auto now = microseconds();
  if (!starvedSince_) {
    starvedSince_ = now;
    starvedDrops_ = 0;
  }
  ++starvedDrops_;
  if (starvedWarned_ || now - starvedSince_ < kStarvedWarning) {
    return;
  }
  starvedWarned_ = true;

  char arrived[64];
  if (lastReceived_) {
    snprintf(arrived, sizeof(arrived), "the last frames arrived %llu s ago",
             static_cast<unsigned long long>((now - lastReceived_) / 1'000'000));
  } else {
    snprintf(arrived, sizeof(arrived), "no frame has arrived");
  }

  uint32_t signals = 0;
  auto unread = base::objectSignals(transport_.channel(), &signals) == SystemCallError::kSuccess &&
                (signals & kSignalReady);
  base::logWarning("%s has had no transmit buffer for %llu s, so it dropped the %llu frame(s) it "
                   "sent meanwhile; %s%s%s.",
                   name_.c_str(),
                   static_cast<unsigned long long>((now - starvedSince_) / 1'000'000),
                   static_cast<unsigned long long>(starvedDrops_), arrived,
                   unread ? "; replies from its driver wait unread" : "",
                   transport_.finished() ? "; its channel to the driver has ended" : "");
}

base::Task Interface::flushTransmit() {
  Running running(running_);
  flushing_ = true;
  while (!outgoing_.empty() && !finished_) {
    auto batch = std::exchange(outgoing_, {});
    auto request = device_.transmitRequest();
    auto frames = request.initFrames(static_cast<unsigned>(batch.size()));
    for (size_t index = 0; index < batch.size(); ++index) {
      frames[index].setBuffer(batch[index].first);
      frames[index].setOffset(headroom_);
      frames[index].setLength(batch[index].second);
    }

    auto sent = co_await request.send();
    if (!sent.ok()) {
      base::logWarning("%s refused frames (%ld).", name_.c_str(), static_cast<long>(sent.status()));
      break;
    }
  }
  flushing_ = false;
}

// Keeps transmit buffers in hand, so sending never waits for the driver. The call waits until at
// least one is free, which once every buffer is here means until one has been sent.
base::Task Interface::acquire() {
  Running running(running_);
  while (!finished_) {
    auto request = device_.acquireRequest();
    request.setCount(transmitBuffers_);
    auto acquired = co_await request.send();
    if (!acquired.ok() || finished_) {
      break;
    }

    for (auto buffer : acquired.results().getBuffers()) {
      stash_.push_back(buffer);
    }

    if (starvedSince_ && !stash_.empty()) {
      if (starvedWarned_) {
        base::logInfo("%s has transmit buffers again, after %llu s; it dropped %llu frame(s).",
                      name_.c_str(),
                      static_cast<unsigned long long>((microseconds() - starvedSince_) / 1'000'000),
                      static_cast<unsigned long long>(starvedDrops_));
      }
      starvedSince_ = 0;
      starvedWarned_ = false;
    }

    // Trying may be refused again, which asks for another turn.
    if (!stash_.empty() && std::exchange(refused_, false)) {
      stack_.resumeTcp(netif_, [this] { return !stash_.empty(); });
    }
  }
}

base::Task Interface::receive() {
  Running running(running_);
  while (!finished_) {
    auto request = device_.receiveRequest();
    auto list = request.initReturned(static_cast<unsigned>(returned_.size()));
    for (size_t index = 0; index < returned_.size(); ++index) {
      list.set(static_cast<unsigned>(index), returned_[index]);
    }
    returned_.clear();

    auto result = co_await request.send();
    if (!result.ok() || finished_) {
      break;
    }

    lastReceived_ = microseconds();
    counters_.overruns = result.results().getOverruns();
    delivering_ = true;
    for (auto frame : result.results().getFrames()) {
      auto buffer = frame.getBuffer();
      if (buffer >= receiveBuffers_ ||
          uint64_t{frame.getOffset()} + frame.getLength() > bufferSize_) {
        base::logWarning("%s delivered a frame outside its pool.", name_.c_str());
        finished_ = true;
        break;
      }

      // A frame is lent to lwIP in the driver's buffer, which stays lent for as long as lwIP holds
      // the frame: briefly for most, but as long as a gap stays open for TCP segments held out of
      // order. Once half the pool is lent, frames are copied and their buffers go straight back,
      // so a connection's window, which may hold more segments than the pool has buffers, never
      // leaves the driver nothing to receive into.
      auto length = static_cast<u16_t>(frame.getLength());
      auto *bytes = pool_ + size_t{buffer} * stride_ + frame.getOffset();
      pbuf *packet = nullptr;
      if (lent_ < receiveBuffers_ / 2) {
        auto &held = received_[buffer];
        held.custom.custom_free_function = freeReceived;
        held.owner = this;
        held.buffer = buffer;
        ++lent_;
        packet = pbuf_alloced_custom(PBUF_RAW, length, PBUF_REF, &held.custom, bytes, length);
      } else {
        returned_.push_back(buffer);
        packet = pbuf_alloc(PBUF_RAW, length, PBUF_RAM);
        if (!packet) {
          ++counters_.receiveDrops;
          continue;
        }
        memcpy(packet->payload, bytes, length);
      }
      ++counters_.receivedFrames;
      counters_.receivedBytes += length;
      if (netif_.input(packet, &netif_) != ERR_OK) {
        ++counters_.receiveDrops;
        pbuf_free(packet);
      }

      // A lease renewed or confirmed with the address it already had changes nothing lwIP reports
      // through the status callback, so the servers that came with it are taken up here.
      if (dhcpReplied_) {
        dhcpReplied_ = false;
        statusChanged();
      }
    }
    delivering_ = false;
    stack_.poke();
  }

  stop();
}

void Interface::freeReceived(pbuf *packet) {
  auto held = reinterpret_cast<Received *>(packet);
  held->owner->returned(held->buffer);
}

// lwIP freed a received frame. Inside the receive loop it goes back with the next receive;
// otherwise, as when TCP drops a segment it had queued, a release returns it now.
void Interface::returned(uint32_t buffer) {
  --lent_;
  if (finished_) {
    return;
  }

  returned_.push_back(buffer);
  if (!delivering_ && !releasing_) {
    stack_.executor().spawn(flushReleases());
  }
}

base::Task Interface::flushReleases() {
  Running running(running_);
  releasing_ = true;
  while (!returned_.empty() && !finished_ && !delivering_) {
    auto batch = std::exchange(returned_, {});
    auto request = device_.releaseRequest();
    auto list = request.initBuffers(static_cast<unsigned>(batch.size()));
    for (size_t index = 0; index < batch.size(); ++index) {
      list.set(static_cast<unsigned>(index), batch[index]);
    }

    if (!(co_await request.send()).ok()) {
      break;
    }
  }
  releasing_ = false;
}

base::Task Interface::followLink() {
  Running running(running_);
  uint64_t since = 0;
  while (!finished_) {
    auto request = device_.linkStateRequest();
    request.setSince(since);
    auto link = co_await request.send();
    if (!link.ok() || finished_) {
      break;
    }

    since = link.results().getGeneration();
    auto up = link.results().getState() == ::Ethernet::Link::UP;
    auto identity = link.results().getIdentity();

    // A new identity on a link that stayed up means a different network may be behind it, which
    // lwIP learns as the link going down and up: DHCP starts again.
    if (up && netif_is_link_up(&netif_) && identity != linkIdentity_) {
      netif_set_link_down(&netif_);
    }
    linkIdentity_ = identity;

    if (up) {
      netif_set_link_up(&netif_);
    } else {
      netif_set_link_down(&netif_);
    }
    stack_.poke();
  }
}

void Interface::dhcpOption(uint8_t option, uint8_t length, pbuf *packet, uint16_t offset) {
  if (option != DHCP_OPTION_DNS_SERVER) {
    return;
  }

  dhcpReplied_ = true;
  offeredDns_.clear();
  for (size_t index = 0; index < length / 4 && index < kMaxDnsServers; ++index) {
    DnsServer server;
    IP_SET_TYPE_VAL(server.address, IPADDR_TYPE_V4);
    if (pbuf_copy_partial(packet, &ip_2_ip4(&server.address)->addr, 4,
                          static_cast<u16_t>(offset + index * 4)) == 4) {
      offeredDns_.push_back(server);
    }
  }
}

void Interface::advertisedDns(const std::vector<std::pair<ip6_addr_t, uint32_t>> &servers) {
  auto now = microseconds();
  for (const auto &[address, lifetime] : servers) {
    DnsServer server;
    ip_addr_copy_from_ip6(server.address, address);
    auto known = std::find_if(advertisedDns_.begin(), advertisedDns_.end(),
                              [&](const auto &held) { return held.server == server; });
    if (!lifetime) {
      if (known != advertisedDns_.end()) {
        advertisedDns_.erase(known);
      }
      continue;
    }

    auto expires = lifetime == 0xffffffffu ? 0 : now + uint64_t{lifetime} * 1'000'000;
    if (known != advertisedDns_.end()) {
      known->expires = expires;
    } else if (advertisedDns_.size() < kMaxDnsServers) {
      advertisedDns_.push_back({server, expires});
    }
  }
  refreshDns();
}

void Interface::expireDns(void *state) { static_cast<Interface *>(state)->refreshDns(); }

void Interface::refreshDns() {
  auto now = microseconds();
  std::erase_if(advertisedDns_,
                [&](const auto &held) { return held.expires && held.expires <= now; });

  auto servers = leasedDns_;
  uint64_t next = 0;
  for (const auto &held : advertisedDns_) {
    if (std::find(servers.begin(), servers.end(), held.server) == servers.end()) {
      servers.push_back(held.server);
    }
    if (held.expires && (!next || held.expires < next)) {
      next = held.expires;
    }
  }

  sys_untimeout(expireDns, this);
  if (next) {
    auto wait = std::min(next - now, kLongestDnsWait);
    sys_timeout(static_cast<u32_t>(wait / 1000 + 1), expireDns, this);
    stack_.poke();
  }

  if (servers != dnsServers_) {
    dnsServers_ = std::move(servers);
    stack_.changed();
  }
}

void Interface::statusChanged() {
  auto leased = dhcpRunning_ && dhcp_supplied_address(&netif_);
  leasedDns_ = leased ? offeredDns_ : std::vector<DnsServer>{};

  // A link that went down may come back on another network, whose routers advertise again.
  if (!netif_is_link_up(&netif_)) {
    advertisedDns_.clear();
  }
  refreshDns();

  // Once per address, since the callbacks also report link changes.
  auto address = *netif_ip4_addr(&netif_);
  if (!ip4_addr_cmp(&address, &announced_)) {
    announced_ = address;
    if (!ip4_addr_isany_val(address)) {
      base::logInfo("%s has %s/%u%s, gateway %s.", name_.c_str(), text(address).c_str(),
                    prefixLength(*netif_ip4_netmask(&netif_)), leased ? " from DHCP" : "",
                    text(*netif_ip4_gw(&netif_)).c_str());
    }
  }

  stack_.chooseDefault();
  stack_.changed();
}

Interface *interfaceOf(const netif *netif) {
  return netif && netif->state && (netif->flags & NETIF_FLAG_ETHARP)
             ? static_cast<Interface *>(netif->state)
             : nullptr;
}

bool preferredRoute(const netif *candidate, const netif *chosen) {
  if (!chosen) {
    return true;
  }
  auto *wanted = interfaceOf(candidate);
  auto *held = interfaceOf(chosen);
  return wanted && held && !wanted->wireless() && held->wireless();
}

netif *ipv6Default() {
  netif *chosen = nullptr;
  for (int slot = 0; slot < LWIP_ND6_NUM_ROUTERS; ++slot) {
    auto *router = default_router_list[slot].neighbor_entry;
    if (!router || !default_router_list[slot].invalidation_timer) {
      continue;
    }
    auto *candidate = router->netif;
    if (!candidate || candidate == chosen || !netif_is_up(candidate) ||
        !netif_is_link_up(candidate)) {
      continue;
    }
    auto addressed = false;
    for (int index = 0; index < LWIP_IPV6_NUM_ADDRESSES; ++index) {
      addressed |= ip6_addr_isvalid(netif_ip6_addr_state(candidate, index)) &&
                   !ip6_addr_islinklocal(netif_ip6_addr(candidate, index));
    }
    if (addressed && preferredRoute(candidate, chosen)) {
      chosen = candidate;
    }
  }
  return chosen;
}

netif *holderOf(const ip_addr_t &address) {
  netif *each = nullptr;
  NETIF_FOREACH(each) {
    if (!netif_is_up(each)) {
      continue;
    }
    if (!IP_IS_V6_VAL(address)) {
      if (!ip4_addr_isany_val(*netif_ip4_addr(each)) &&
          ip4_addr_eq(ip_2_ip4(&address), netif_ip4_addr(each))) {
        return each;
      }
      continue;
    }
    for (int index = 0; index < LWIP_IPV6_NUM_ADDRESSES; ++index) {
      if (ip6_addr_isvalid(netif_ip6_addr_state(each, index)) &&
          ip6_addr_zoneless_eq(ip_2_ip6(&address), netif_ip6_addr(each, index))) {
        return each;
      }
    }
  }
  return nullptr;
}

namespace {
// The device interface whose subnet holds `destination`, the preferred one of several, or null.
netif *onSubnet(const ip4_addr_t *destination) {
  netif *chosen = nullptr;
  netif *each = nullptr;
  NETIF_FOREACH(each) {
    if (interfaceOf(each) && netif_is_up(each) && netif_is_link_up(each) &&
        !ip4_addr_isany_val(*netif_ip4_addr(each)) &&
        ip4_addr_net_eq(destination, netif_ip4_addr(each), netif_ip4_netmask(each)) &&
        preferredRoute(each, chosen)) {
      chosen = each;
    }
  }
  return chosen;
}

// Whether `destination` is on the link `netif` is on: in one of its addresses' /64s, as lwIP keeps
// them, or in a prefix a router advertised there as on-link. Never for a tunnel, whose address is
// on no link.
bool onLink(const netif *netif, const ip6_addr_t *destination) {
  if (tunnelOf(netif)) {
    return false;
  }
  for (int index = 0; index < LWIP_IPV6_NUM_ADDRESSES; ++index) {
    if (ip6_addr_isvalid(netif_ip6_addr_state(netif, index)) &&
        ip6_addr_net_eq(destination, netif_ip6_addr(netif, index))) {
      return true;
    }
  }
  for (int slot = 0; slot < LWIP_ND6_NUM_PREFIXES; ++slot) {
    if (prefix_list[slot].netif == netif && prefix_list[slot].invalidation_timer &&
        ip6_addr_net_eq(destination, &prefix_list[slot].prefix)) {
      return true;
    }
  }
  return false;
}

bool advertisedRouter(const netif *netif) {
  for (int slot = 0; slot < LWIP_ND6_NUM_ROUTERS; ++slot) {
    auto *router = default_router_list[slot].neighbor_entry;
    if (router && router->netif == netif && default_router_list[slot].invalidation_timer) {
      return true;
    }
  }
  return false;
}
} // namespace

bool isOnLink(const netif &netif, const ip_addr_t &address) {
  if (IP_IS_V6_VAL(address)) {
    return ip6_addr_islinklocal(ip_2_ip6(&address)) || onLink(&netif, ip_2_ip6(&address));
  }
  return !ip4_addr_isany_val(*netif_ip4_addr(&netif)) &&
         ip4_addr_net_eq(ip_2_ip4(&address), netif_ip4_addr(&netif), netif_ip4_netmask(&netif));
}

bool isNearby(const ip_addr_t &address) {
  if (holderOf(address)) {
    return true;
  }
  if (!IP_IS_V6_VAL(address)) {
    return onSubnet(ip_2_ip4(&address)) != nullptr;
  }
  netif *each = nullptr;
  NETIF_FOREACH(each) {
    if (netif_is_up(each) && netif_is_link_up(each) && onLink(each, ip_2_ip6(&address))) {
      return true;
    }
  }
  return false;
}

bool route(const ip_addr_t &local, const ip_addr_t &remote, ip_addr_t &source) {
  // ip_route reads the source as the destination's family, and an unbound pcb's may be the other's.
  auto ipv6 = IP_IS_V6_VAL(remote);
  ip_addr_t from = local;
  if (ip_addr_isany_val(local) || (IP_IS_V6_VAL(local) != ipv6)) {
    from = ipv6 ? *IP6_ADDR_ANY : *IP4_ADDR_ANY;
  }

  auto *netif = ip_route(&from, &remote);
  if (!netif) {
    return false;
  }

  // A tunnel needs no gateway, and has an address of each family it has routes of. From its own
  // address everything goes there, so only its routes say what that reaches.
  if (auto *tunnel = tunnelOf(netif)) {
    const auto *routes = tunnelRoutes();
    if (ip_addr_isany_val(from)) {
      auto *address = ip_netif_get_local_ip(netif, &remote);
      if (address) {
        ip_addr_copy(source, *address);
      }
      return address != nullptr;
    }
    ip_addr_copy(source, from);
    return routes && routes->find(addressOf(remote), tunnel);
  }

  auto offLink = false;
  if (ipv6) {
    auto *destination = ip_2_ip6(&remote);
    offLink = !ip6_addr_islinklocal(destination) && !ip6_addr_ismulticast(destination) &&
              !ip6_addr_isloopback(destination) && !onLink(netif, destination);
    if (offLink && !advertisedRouter(netif)) {
      return false;
    }
  } else {
    auto *destination = ip_2_ip4(&remote);
    offLink = !ip4_addr_isbroadcast(destination, netif) && !ip4_addr_ismulticast(destination) &&
              !ip4_addr_islinklocal(destination) && !ip4_addr_isloopback(destination) &&
              !ip4_addr_net_eq(destination, netif_ip4_addr(netif), netif_ip4_netmask(netif));
    if (offLink && ip4_addr_isany_val(*netif_ip4_gw(netif))) {
      return false;
    }
  }

  if (!ip_addr_isany_val(from)) {
    ip_addr_copy(source, from);
    return true;
  }
  auto *chosen = ip_netif_get_local_ip(netif, &remote);
  if (!chosen || (ipv6 && offLink && ip6_addr_islinklocal(ip_2_ip6(chosen)))) {
    return false;
  }
  ip_addr_copy(source, *chosen);
  return true;
}
} // namespace desktop::network

// lwIP passes the netif that accepted the packet, which for a reply to an interface with no address
// yet can be another, such as loopback. The one it arrived on is the one being configured.
extern "C" void desktopDhcpOption(netif *, u8_t, u8_t option, u8_t length, pbuf *packet,
                                  u16_t offset) {
  auto *netif = ip_current_input_netif();
  if (netif && netif->state && (netif->flags & NETIF_FLAG_ETHARP)) {
    static_cast<desktop::network::Interface *>(netif->state)
        ->dhcpOption(option, length, packet, offset);
  }
}

extern "C" netif *desktopIp4Route(const ip4_addr_t *source, const ip4_addr_t *destination) {
  using namespace desktop::network;
  // From ip4_route, which has already looked for the subnet and only wants a fallback.
  if (!source) {
    return nullptr;
  }

  // This machine's own addresses loop back on the interface that has them, whatever the source.
  ip_addr_t address;
  ip_addr_copy_from_ip4(address, *destination);
  if (auto *holder = holderOf(address)) {
    return holder;
  }

  if (!ip4_addr_isany(source)) {
    ip_addr_copy_from_ip4(address, *source);
    auto *holder = holderOf(address);
    return holder && netif_is_link_up(holder) ? holder : nullptr;
  }

  // The subnets the machine is on, then the tunnels.
  if (auto *nearby = onSubnet(destination)) {
    return nearby;
  }
  return tunnelFor(addressOf(*destination));
}

// Runs before lwIP's own choice for every IPv6 destination with no scope. lwIP would send off-link
// traffic to the first router it knows, wherever it is; this sends it through the tunnel with a
// route for it, or ipv6Default's interface. Null leaves the choice to lwIP, which it makes for
// on-link destinations and, by the interface that has it, for traffic from a device's address.
extern "C" netif *desktopIp6Route(const ip6_addr_t *source, const ip6_addr_t *destination) {
  using namespace desktop::network;
  ip_addr_t address;
  ip_addr_copy_from_ip6(address, *destination);
  if (auto *holder = holderOf(address)) {
    return holder;
  }

  auto bound = source && !ip6_addr_isany(source);
  if (bound) {
    ip_addr_copy_from_ip6(address, *source);
    auto *holder = holderOf(address);
    return tunnelOf(holder) ? holder : nullptr;
  }

  netif *each = nullptr;
  NETIF_FOREACH(each) {
    if (netif_is_up(each) && netif_is_link_up(each) && onLink(each, destination)) {
      return nullptr;
    }
  }
  if (auto *tunnel = tunnelFor(addressOf(*destination))) {
    return tunnel;
  }
  return ipv6Default();
}
