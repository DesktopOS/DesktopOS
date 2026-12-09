/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tunnels
 *   Desktop Network Service
 **********************************************************/
#include "tunnel.h"

#include "addresses.h"
#include "domains.h"

#include <algorithm>
#include <base/error.h>
#include <base/log.h>
#include <cctype>
#include <errno.h>
#include <lwip/ip.h>
#include <lwip/pbuf.h>
#include <lwip/priv/nd6_priv.h>
#include <lwip/prot/ip4.h>
#include <lwip/prot/ip6.h>
#include <new>
#include <open/intent.h>
#include <optional>
#include <string_view>
#include <utility>

namespace desktop::network {
namespace {
// How many tunnels there may be, and how many routes among them all. Network.configuration lists
// every route, and its reply has to fit one message.
constexpr size_t kMaxTunnels = 8;
constexpr size_t kMaxRoutes = 512;

// How many domains there may be among every tunnel's, those to ask about and those to search, and
// how many bytes of names, for the same reason; and how many DNS servers one tunnel may name.
constexpr size_t kMaxDomains = 256;
constexpr size_t kMaxDomainBytes = 8192;
constexpr size_t kMaxServers = 16;

// How many packets one tunnel gives lwIP before the rest of the service has a turn.
constexpr unsigned kBatch = 64;

// The slot of a tunnel's IPv6 address. lwIP looks for routers to solicit on a netif with an address
// in slot 0, which is for the link-local one a tunnel has not got.
constexpr int kIpv6Slot = 1;

constexpr auto kProviderPageRights = PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                     PagesetRights::kObserve | PagesetRights::kRead |
                                     PagesetRights::kWrite;

constexpr uint32_t kFollowedBits = kTunnelPackets | kTunnelRoom | kSignalPeerClosed;

SystemCallError errorOf(int error) { return static_cast<SystemCallError>(error); }

Tunnels *theTunnels = nullptr;
bool outsideTunnels = false;

// An address of either family, or nothing if it is neither four nor sixteen bytes.
std::optional<Address> read(::Network::Address::Reader reader) {
  Address address;
  if (reader.isIpv4() && reader.getIpv4().size() == 4) {
    memcpy(address.bytes.data(), reader.getIpv4().begin(), 4);
    return address;
  }
  if (reader.isIpv6() && reader.getIpv6().size() == 16) {
    address.ipv6 = true;
    memcpy(address.bytes.data(), reader.getIpv6().begin(), 16);
    return address;
  }
  return std::nullopt;
}

std::string text(const Address &address) {
  char buffer[IPADDR_STRLEN_MAX];
  auto converted = lwipAddress(address);
  std::string written = ipaddr_ntoa_r(&converted, buffer, sizeof(buffer)) ? buffer : "?";
  for (auto &character : written) {
    character = static_cast<char>(tolower(static_cast<unsigned char>(character)));
  }
  return written;
}

uint16_t get16(const uint8_t *at) { return static_cast<uint16_t>((at[0] << 8) | at[1]); }

// How many domains a tunnel names, and the bytes they take, added to what is there.
void count(const TunnelNames &names, size_t &domains, size_t &bytes) {
  for (const auto *list : {&names.domains, &names.search}) {
    domains += list->size();
    for (const auto &domain : *list) {
      bytes += domain.size();
    }
  }
}

// What a provider says of names, or an errno value: EINVAL or, for too many servers, ENOSPC.
int readNames(::Tunnel::ConfigureParams::Reader params, TunnelNames &names) {
  for (auto given : params.getDnsServers()) {
    auto address = read(given);
    if (!address || !tunnelable(*address)) {
      return EINVAL;
    }
    names.servers.push_back({lwipAddress(*address), 53});
  }
  if (names.servers.size() > kMaxServers) {
    return ENOSPC;
  }

  auto domains = [](auto list, std::vector<std::string> &into) {
    for (auto given : list) {
      std::string domain(given.begin(), given.size());
      if (!normalizeName(domain)) {
        return false;
      }
      into.push_back(std::move(domain));
    }
    return true;
  };
  if (!domains(params.getDnsDomains(), names.domains) ||
      !domains(params.getSearchDomains(), names.search) ||
      (names.servers.empty() && !names.domains.empty())) {
    return EINVAL;
  }
  return 0;
}
} // namespace

Tunnel::Tunnel(Tunnels &table, std::shared_ptr<const Reach> reach, Socket::Payer payer)
    : table_(table), stack_(table.stack()), reach_(std::move(reach)), payer_(std::move(payer)) {}

Tunnel::~Tunnel() { remove(); }

void Tunnel::start() {
  // Charged to the provider, as a socket's pages are to its client.
  pages_ = base::Pageset::create(kTunnelPagesSize);
  pages_.alloc(0, kTunnelPagesSize);
  if (payer_) {
    pages_.chargeIfRunning(payer_->handle());
  }
  mapping_ = base::Vmar::reserve(kCurrentAddressSpace, kTunnelPagesSize);
  auto *base = reinterpret_cast<uint8_t *>(
      mapping_.map(pages_, kTunnelPagesSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                   0, mapping_.start()));
  header_ = new (base) TunnelHeader{};
  outgoing_ = base + kTunnelHeaderSize;
  incoming_ = outgoing_ + kTunnelRingSize;
  handed_.pages = pages_.duplicate(kProviderPageRights);

  auto events = base::Event::create();
  event_ = std::move(events.first);
  handed_.event = std::move(events.second);

  auto channels = base::Channel::create();
  handed_.channel = std::move(channels.second);
  server_ =
      std::make_unique<rpc::Tunnel::Server>(stack_.executor(), std::move(channels.first), *this);
  server_->onEnded(ended, this);
  server_->start();

  following_ = true;
  stack_.executor().spawn(follow(shared_from_this()));
}

base::rpc::Handled Tunnel::configure(ConfigureContext context) {
  auto mtu = context.params().getMtu();
  if (mtu < kTunnelMinMtu || mtu > kTunnelMaxMtu) {
    context.fail(errorOf(EINVAL));
    co_return;
  }

  // By family: IPv4, then IPv6.
  std::optional<Address> addresses[2];
  for (auto given : context.params().getAddresses()) {
    auto address = read(given);
    if (!address || !tunnelable(*address) || addresses[address->ipv6]) {
      context.fail(errorOf(EINVAL));
      co_return;
    }
    auto converted = lwipAddress(*address);
    if (auto *holder = holderOf(converted); holder && (holder != &netif_)) {
      context.fail(errorOf(EADDRINUSE));
      co_return;
    }
    addresses[address->ipv6] = address;
  }

  std::vector<Prefix> routes;
  for (auto given : context.params().getRoutes()) {
    auto address = read(given.getAddress());
    if (!address || given.getLength() > address->bits() || !addresses[address->ipv6]) {
      context.fail(errorOf(EINVAL));
      co_return;
    }
    routes.push_back({*address, given.getLength()});
  }

  const auto &held = table_.routes().all();
  auto others = std::count_if(held.begin(), held.end(),
                              [&](const auto &route) { return route.tunnel != this; });
  if (routes.size() + static_cast<size_t>(others) > kMaxRoutes) {
    context.fail(errorOf(ENOSPC));
    co_return;
  }

  TunnelNames names;
  auto error = readNames(context.params(), names);
  auto silent = names == TunnelNames{};
  if (!error && !silent && !addresses[0] && !addresses[1]) {
    error = EINVAL;
  }
  size_t domains = 0;
  size_t bytes = 0;
  count(names, domains, bytes);
  for (const auto &tunnel : table_.all()) {
    if (tunnel.get() != this && tunnel->names()) {
      count(*tunnel->names(), domains, bytes);
    }
  }
  if (!error && (domains > kMaxDomains || bytes > kMaxDomainBytes)) {
    error = ENOSPC;
  }
  if (error) {
    context.fail(errorOf(error));
    co_return;
  }

  if (!addresses[0] && !addresses[1]) {
    remove();
    context.reply();
    co_return;
  }

  auto announced = added_;
  if (!added_) {
    auto name = "tunnel/" + std::to_string(table_.freeNumber());
    if (!netif_add(&netif_, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4, this, initialize,
                   ip_input)) {
      base::logWarning("lwIP refused %s.", name.c_str());
      context.fail(errorOf(ENOBUFS));
      co_return;
    }
    name_ = std::move(name);
    added_ = true;
    counters_ = {};
    netif_set_link_up(&netif_);
    netif_set_up(&netif_);
    netif_.rs_count = 0;
  }

  netif_.mtu = static_cast<u16_t>(mtu);
  netif_.mtu6 = static_cast<u16_t>(mtu);

  // An address left as it is keeps its connections; lwIP ends those on one that goes. The gateway
  // is the address itself, since lwIP sends what is for a point-to-point netif's gateway there, and
  // no other destination is this one's by lwIP's own reckoning.
  ip4_addr_t ipv4{};
  ip4_addr_t netmask{};
  if (addresses[0]) {
    ipv4 = *ip_2_ip4(&static_cast<const ip_addr_t &>(lwipAddress(*addresses[0])));
    netmask.addr = IPADDR_BROADCAST;
  }
  announced = announced && ip4_addr_eq(&ipv4, netif_ip4_addr(&netif_));
  netif_set_addr(&netif_, &ipv4, &netmask, &ipv4);

  auto had = ip6_addr_isvalid(netif_ip6_addr_state(&netif_, kIpv6Slot))
                 ? std::optional(addressOf(*netif_ip6_addr(&netif_, kIpv6Slot)))
                 : std::nullopt;
  if (had != addresses[1]) {
    announced = false;
    if (had) {
      netif_ip6_addr_set_state(&netif_, kIpv6Slot, IP6_ADDR_INVALID);
    }
    if (addresses[1]) {
      // With lifetimes that never end rather than none: lwIP takes an address with none to be on a
      // /64 of its own.
      auto converted = lwipAddress(*addresses[1]);
      netif_ip6_addr_set(&netif_, kIpv6Slot, ip_2_ip6(&converted));
      netif_ip6_addr_set_valid_life(&netif_, kIpv6Slot, IP6_ADDR_LIFE_INFINITE);
      netif_ip6_addr_set_pref_life(&netif_, kIpv6Slot, IP6_ADDR_LIFE_INFINITE);
      netif_ip6_addr_set_state(&netif_, kIpv6Slot, IP6_ADDR_PREFERRED);
    }
  }

  table_.routes().replace(this, routes);

  // Left as they are when nothing changed, since the resolver forgets its answers when they do.
  if (silent) {
    names_.reset();
  } else if (!names_ || !(*names_ == names)) {
    names_ = std::make_shared<const TunnelNames>(std::move(names));
  }
  stack_.changed();
  stack_.poke();

  if (!announced) {
    std::string listed;
    for (const auto &address : addresses) {
      if (address) {
        listed += (listed.empty() ? "" : " and ") + text(*address);
      }
    }
    base::logInfo("%s, which %s provides, has %s.", name_.c_str(), reach_->application.c_str(),
                  listed.c_str());
  }

  context.results().setName(name_);
  context.results().setIndex(netif_get_index(&netif_));
  context.reply();
}

err_t Tunnel::initialize(netif *netif) {
  // No broadcast, no address resolution, no multicast: every packet for the netif goes to `output`
  // as it is.
  netif->name[0] = 't';
  netif->name[1] = 'n';
  netif->mtu = kTunnelMinMtu;
  netif->output = output;
  netif->output_ip6 = outputIpv6;
  return ERR_OK;
}

err_t Tunnel::output(netif *netif, pbuf *packet, const ip4_addr_t *) {
  return static_cast<Tunnel *>(netif->state)->enqueue(packet);
}

err_t Tunnel::outputIpv6(netif *netif, pbuf *packet, const ip6_addr_t *) {
  return static_cast<Tunnel *>(netif->state)->enqueue(packet);
}

err_t Tunnel::enqueue(const pbuf *packet) {
  auto need = tunnelSpace(packet->tot_len);
  auto fits = [&] {
    auto tail = header_->outgoingTail.load(std::memory_order_acquire);
    return kTunnelRingSize - base::ringUsed(outgoingHead_, tail, kTunnelRingSize) >= need;
  };

  // As for a device with no transmit buffer: TCP keeps what it was sending until there is room, and
  // anything else is lost. `added_` is false while lwIP resets the connections of an interface
  // being removed.
  auto room = added_ && event_.valid() && fits();
  if (!room && added_ && event_.valid()) {
    header_->outgoingWanted.store(1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    room = fits();
    refused_ = refused_ || !room;
  }
  if (!room) {
    ++counters_.sendDrops;
    return ERR_MEM;
  }

  uint32_t length = packet->tot_len;
  auto at = outgoingHead_;
  base::ringWrite(outgoing_, kTunnelRingSize, at, &length, sizeof(length));
  at += sizeof(length);
  for (auto *part = packet; part; part = part->next) {
    base::ringWrite(outgoing_, kTunnelRingSize, at, part->payload, part->len);
    at += part->len;
    if (part->len == part->tot_len) {
      break;
    }
  }
  outgoingHead_ += need;
  header_->outgoingHead.store(outgoingHead_, std::memory_order_release);
  ++counters_.sentFrames;
  counters_.sentBytes += length;

  if (!announcing_) {
    announcing_ = true;
    stack_.executor().spawn(announce(shared_from_this()));
  }
  return ERR_OK;
}

base::Task Tunnel::announce(std::shared_ptr<Tunnel>) {
  announcing_ = false;
  if (event_.valid()) {
    (void)event_.signalPeer(0, kTunnelPackets);
  }
  co_return;
}

base::Task Tunnel::follow(std::shared_ptr<Tunnel>) {
  while (event_.valid()) {
    base::Awaitable signaled(stack_.executor(), event_.handle(), kFollowedBits);
    if (co_await signaled != SystemCallError::kSuccess || !event_.valid()) {
      break;
    }

    // Cleared before the rings are read, so a signal made meanwhile is not lost.
    event_.signal(kTunnelPackets | kTunnelRoom, 0);

    if (refused_) {
      refused_ = false;
      stack_.resumeTcp(netif_, [this] {
        auto tail = header_->outgoingTail.load(std::memory_order_acquire);
        return kTunnelRingSize - base::ringUsed(outgoingHead_, tail, kTunnelRingSize) >=
               tunnelSpace(netif_.mtu);
      });
    }

    // The rest of a long queue waits for another signal, which reaches this executor after whatever
    // its port already holds: frames from the devices among them.
    if (deliver()) {
      event_.signal(0, kTunnelPackets);
    } else if (signaled.observed() & kSignalPeerClosed) {
      break;
    }
  }

  following_ = false;
  finish();
}

bool Tunnel::deliver() {
  // No more than a full ring, however far the provider says it wrote.
  auto start = incomingTail_;
  auto head = start + base::ringUsed(header_->incomingHead.load(std::memory_order_acquire), start,
                                     kTunnelRingSize);
  for (unsigned count = 0; (count < kBatch) && (incomingTail_ != head); ++count) {
    uint32_t length = 0;
    base::ringRead(incoming_, kTunnelRingSize, incomingTail_, &length, sizeof(length));
    auto available = head - incomingTail_;
    if (!length || (length > kTunnelMaxMtu) || (tunnelSpace(length) > available)) {
      if (!malformed_) {
        malformed_ = true;
        base::logWarning("%s's incoming ring, which %s fills, is malformed.",
                         added_ ? name_.c_str() : "A tunnel", reach_->application.c_str());
      }
      incomingTail_ = head;
      break;
    }

    // Copied out before anything looks at it, since the provider can still write the ring.
    auto *packet = pbuf_alloc(PBUF_RAW, static_cast<u16_t>(length), PBUF_RAM);
    if (packet) {
      base::ringRead(incoming_, kTunnelRingSize, incomingTail_ + sizeof(length), packet->payload,
                     length);
    }
    incomingTail_ += tunnelSpace(length);
    ++counters_.receivedFrames;
    counters_.receivedBytes += length;
    if (!packet || !added_ || !allowed(packet) || (netif_.input(packet, &netif_) != ERR_OK)) {
      ++counters_.receiveDrops;
      if (packet) {
        pbuf_free(packet);
      }
    }
  }

  if (incomingTail_ != start) {
    header_->incomingTail.store(incomingTail_, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (header_->incomingWanted.load(std::memory_order_relaxed) &&
        tunnelRoomy(base::ringUsed(header_->incomingHead.load(std::memory_order_acquire),
                                   incomingTail_, kTunnelRingSize)) &&
        header_->incomingWanted.exchange(0, std::memory_order_relaxed) && event_.valid()) {
      (void)event_.signalPeer(0, kTunnelRoom);
    }
    stack_.poke();
  }
  return incomingTail_ != head;
}

bool Tunnel::allowed(pbuf *packet) const {
  auto *bytes = static_cast<uint8_t *>(packet->payload);
  size_t length = packet->tot_len;
  Address source;
  Address destination;
  auto addressed = false;
  if ((bytes[0] >> 4) == 4) {
    size_t header = size_t{bytes[0] & 0x0fu} * 4;
    if (length < IP_HLEN || header < IP_HLEN || get16(bytes + 2) < header ||
        get16(bytes + 2) > length) {
      return false;
    }
    memcpy(source.bytes.data(), bytes + 12, 4);
    memcpy(destination.bytes.data(), bytes + 16, 4);
    addressed = destination == addressOf(*netif_ip4_addr(&netif_));
  } else if ((bytes[0] >> 4) == 6) {
    if (length < IP6_HLEN || get16(bytes + 4) > length - IP6_HLEN) {
      return false;
    }
    source.ipv6 = destination.ipv6 = true;
    memcpy(source.bytes.data(), bytes + 8, 16);
    memcpy(destination.bytes.data(), bytes + 24, 16);
    addressed = ip6_addr_isvalid(netif_ip6_addr_state(&netif_, kIpv6Slot)) &&
                (destination == addressOf(*netif_ip6_addr(&netif_, kIpv6Slot)));

    // lwIP keeps the neighbors and routers of every link in one table, and believes what it is told
    // of them by packets no router can have passed on, which have the highest hop limit. Nobody at
    // the far end of a tunnel is on a link of this machine's.
    if (bytes[7] == ND6_HOPLIM) {
      --bytes[7];
    }
  }
  if (!addressed) {
    return false;
  }

  // From where a reply would go: what this machine would send there goes into this tunnel.
  const auto *route = table_.routes().find(source);
  return route && (route->tunnel == this) && !isNearby(lwipAddress(source));
}

base::rpc::Handled Tunnel::signIn(SignInContext context) {
  std::string page = context.params().getUrl().cStr();
  std::string_view host = page;
  auto web = page.starts_with("https://") || page.starts_with("http://");
  if (web) {
    host.remove_prefix(host.find("//") + 2);
  }
  auto plain = std::ranges::all_of(page, [](char each) { return (each > ' ') && (each < 0x7f); });
  if (!page.empty() &&
      (!web || host.empty() || !plain || (page.size() > open::Intent::kMaximumUrl))) {
    context.fail(errorOf(EINVAL));
    co_return;
  }

  if (std::exchange(signInPage_, page) != page) {
    stack_.changed();
  }
  context.reply();
}

void Tunnel::remove() {
  if (!added_) {
    return;
  }

  // The routes first, so nothing more is sent here but the resets lwIP sends as netif_remove ends
  // the interface's connections, which `added_` drops.
  table_.routes().replace(this, {});
  names_.reset();
  added_ = false;

  // What this machine has sent itself at the tunnel's address is queued on the netif.
  netif_poll(&netif_);
  netif_remove(&netif_);
  base::logInfo("%s is gone.", name_.c_str());
  name_.clear();
  stack_.changed();
}

void Tunnel::ended(void *state) { static_cast<Tunnel *>(state)->close(); }

void Tunnel::close() {
  providerGone_ = true;
  remove();
  if (!std::exchange(signInPage_, {}).empty()) {
    stack_.changed();
  }
  finish();
}

void Tunnel::finish() {
  if (!providerGone_ || finished_) {
    return;
  }

  // `follow` ends once the event closes.
  if (following_) {
    event_ = {};
    return;
  }

  finished_ = true;
  table_.drop(this);
}

Tunnels::Tunnels(Stack &stack) : stack_(stack) { theTunnels = this; }

Tunnels::~Tunnels() {
  tunnels_.clear();
  theTunnels = nullptr;
}

int Tunnels::open(std::shared_ptr<const Reach> reach, Socket::Payer payer, Handed &handed) {
  // The Loader's own connections have no session to tell their sockets by.
  if (!reach->tunnel || !reach->session) {
    base::logWarning("%s may not provide a tunnel: it was not given network:tunnel.",
                     reach->application.c_str());
    return EACCES;
  }
  if (tunnels_.size() >= kMaxTunnels) {
    return ENOSPC;
  }

  try {
    auto tunnel = std::make_shared<Tunnel>(*this, std::move(reach), std::move(payer));
    tunnel->start();
    handed = std::move(tunnel->handed());
    tunnels_.push_back(std::move(tunnel));
    return 0;
  } catch (const std::exception &thrown) {
    base::logWarning("A tunnel could not be created: %s.", thrown.what());
    return static_cast<int>(base::errorOf(thrown));
  }
}

std::vector<std::shared_ptr<const TunnelNames>> Tunnels::names() const {
  std::vector<std::shared_ptr<const TunnelNames>> all;
  for (const auto &tunnel : tunnels_) {
    if (tunnel->names()) {
      all.push_back(tunnel->names());
    }
  }
  return all;
}

unsigned Tunnels::freeNumber() const {
  for (unsigned number = 0;; ++number) {
    auto name = "tunnel/" + std::to_string(number);
    if (std::none_of(tunnels_.begin(), tunnels_.end(),
                     [&](const auto &tunnel) { return tunnel->name() == name; })) {
      return number;
    }
  }
}

void Tunnels::drop(Tunnel *tunnel) { stack_.executor().spawn(dropLater(tunnel)); }

base::Task Tunnels::dropLater(Tunnel *tunnel) {
  std::erase_if(tunnels_, [&](const auto &held) { return held.get() == tunnel; });
  co_return;
}

Tunnel *tunnelOf(const netif *netif) {
  return netif && (netif->output == Tunnel::output) ? static_cast<Tunnel *>(netif->state) : nullptr;
}

const RouteTable *tunnelRoutes() {
  return theTunnels && !theTunnels->routes().empty() ? &theTunnels->routes() : nullptr;
}

bool providesTunnel(const Reach &reach) {
  return theTunnels && reach.session &&
         std::any_of(theTunnels->all().begin(), theTunnels->all().end(), [&](const auto &tunnel) {
           return tunnel->provider().session == reach.session;
         });
}

OutsideTunnels::OutsideTunnels(bool outside) : before_(outsideTunnels) {
  outsideTunnels = outsideTunnels || outside;
}

OutsideTunnels::~OutsideTunnels() { outsideTunnels = before_; }

netif *tunnelFor(const Address &destination) {
  const auto *routes = outsideTunnels ? nullptr : tunnelRoutes();
  const auto *route = routes ? routes->find(destination) : nullptr;
  return route ? &route->tunnel->lwip() : nullptr;
}
} // namespace desktop::network

namespace {
// Whether a packet for `destination` that arrived on `input` is for the address of a tunnel it did
// not come through. Only what comes through a tunnel, and this machine itself, reaches its address:
// a host on a local network could otherwise send to it directly.
bool misdirected(const desktop::network::Address &destination, const netif *input) {
  using namespace desktop::network;
  if (tunnelOf(input)) {
    return false;
  }
  auto address = lwipAddress(destination);
  return tunnelOf(holderOf(address)) != nullptr;
}
} // namespace

extern "C" int desktopIp4Input(pbuf *packet, netif *input) {
  using namespace desktop::network;
  if (!theTunnels || theTunnels->all().empty() || packet->len < IP_HLEN) {
    return 0;
  }
  Address destination;
  memcpy(destination.bytes.data(), static_cast<const uint8_t *>(packet->payload) + 16, 4);
  if (!misdirected(destination, input)) {
    return 0;
  }
  pbuf_free(packet);
  return 1;
}

extern "C" int desktopIp6Input(pbuf *packet, netif *input) {
  using namespace desktop::network;
  if (!theTunnels || theTunnels->all().empty() || packet->len < IP6_HLEN) {
    return 0;
  }
  Address destination;
  destination.ipv6 = true;
  memcpy(destination.bytes.data(), static_cast<const uint8_t *>(packet->payload) + 24, 16);
  if (!misdirected(destination, input)) {
    return 0;
  }
  pbuf_free(packet);
  return 1;
}
