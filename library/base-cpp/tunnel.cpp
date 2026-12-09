/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tunnel providers
 *   Desktop C++ Base Library
 **********************************************************/
#include <base/channel.h>
#include <base/error.h>
#include <base/event.h>
#include <base/object.h>
#include <base/pageset.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/signal.h>
#include <base/vmar.h>
#include <errno.h>
#include <network.capnp.h>
#include <network.rpc.h>
#include <network/tunnel.h>

namespace desktop::network {

// One thread at a time uses each ring, and the calls.
struct TunnelProvider::State {
  std::mutex configuring;
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Tunnel::Client> client;
  std::string name;
  uint32_t index = 0;

  base::Pageset pages;
  base::Vmar mapping;
  base::Event event;
  TunnelHeader *header = nullptr;
  uint8_t *outgoing = nullptr;
  uint8_t *incoming = nullptr;

  std::mutex receiving;
  uint32_t outgoingTail = 0;

  std::mutex sending;
  uint32_t incomingHead = 0;

  // Waits for `bit`, which is cleared here once the caller has seen it, or for the service to go.
  int wait(uint32_t bit, base::Deadline deadline);
};

namespace {
// The service fails calls with errno values; a channel that has gone means the service has.
int errnoOf(SystemCallError status, const base::rpc::Client &transport) {
  if (status == SystemCallError::kPeerClosed || status == SystemCallError::kCanceled ||
      transport.finished()) {
    return ENETDOWN;
  }
  return static_cast<int>(status);
}

void setAddress(::Network::Address::Builder builder, const Address &address) {
  auto bytes = address.ipv6 ? builder.initIpv6(16) : builder.initIpv4(4);
  memcpy(bytes.begin(), address.bytes.data(), bytes.size());
}
} // namespace

int TunnelProvider::State::wait(uint32_t bit, base::Deadline deadline) {
  return base::interruptible(true, [&] {
    auto error =
        base::awaitSignals(event.handle(), bit | kSignalPeerClosed, base::systemDeadline(deadline));
    if (error) {
      return error;
    }
    uint32_t bits = 0;
    if (base::objectSignals(event.handle(), &bits) != SystemCallError::kSuccess ||
        (bits & kSignalPeerClosed)) {
      return ENETDOWN;
    }
    return 0;
  });
}

TunnelProvider::TunnelProvider() : state_(std::make_unique<State>()) {}
TunnelProvider::~TunnelProvider() = default;

int TunnelProvider::open() {
  std::lock_guard held(state_->configuring);
  if (state_->header) {
    return EALREADY;
  }

  auto reached = base::openService("network");
  if (!reached.ok()) {
    return reached.status() == SystemCallError::kAccessDenied ? EACCES : ENETDOWN;
  }

  // Kept only for the call: a tunnel has a channel of its own.
  base::rpc::Client network(reached.handles.service.take(), rpc::Network::kInterfaceId);
  auto opened = rpc::Network::Client(network).tunnelRequest().send().wait();
  if (!opened.ok()) {
    return errnoOf(opened.status(), network);
  }

  try {
    auto &state = *state_;
    state.pages = opened.handles.pages.take();
    state.event = opened.handles.event.take();
    state.mapping = base::Vmar::reserve(kCurrentAddressSpace, kTunnelPagesSize);
    auto *base = reinterpret_cast<uint8_t *>(
        state.mapping.map(state.pages, kTunnelPagesSize, MemoryPermissions::kReadWrite,
                          MemoryCache::kWriteBack, 0, state.mapping.start()));
    state.header = reinterpret_cast<TunnelHeader *>(base);
    state.outgoing = base + kTunnelHeaderSize;
    state.incoming = state.outgoing + kTunnelRingSize;
    state.transport = std::make_unique<base::rpc::Client>(opened.handles.tunnel.take(),
                                                          rpc::Tunnel::kInterfaceId);
    state.client = std::make_unique<rpc::Tunnel::Client>(*state.transport);
  } catch (const std::exception &thrown) {
    state_ = std::make_unique<State>();
    return static_cast<int>(base::errorOf(thrown));
  }
  return 0;
}

int TunnelProvider::configure(const TunnelConfiguration &configuration) {
  auto &state = *state_;
  std::lock_guard held(state.configuring);
  if (!state.client) {
    return ENOTCONN;
  }

  auto request = state.client->configureRequest();
  request.setMtu(configuration.mtu);
  auto addresses = request.initAddresses(static_cast<unsigned>(configuration.addresses.size()));
  for (unsigned index = 0; index < addresses.size(); ++index) {
    setAddress(addresses[index], configuration.addresses[index]);
  }
  auto routes = request.initRoutes(static_cast<unsigned>(configuration.routes.size()));
  for (unsigned index = 0; index < routes.size(); ++index) {
    const auto &route = configuration.routes[index];
    if (route.length > route.address.bits()) {
      return EINVAL;
    }
    setAddress(routes[index].initAddress(), route.address);
    routes[index].setLength(static_cast<uint8_t>(route.length));
  }

  auto servers = request.initDnsServers(static_cast<unsigned>(configuration.dnsServers.size()));
  for (unsigned index = 0; index < servers.size(); ++index) {
    setAddress(servers[index], configuration.dnsServers[index]);
  }
  auto domains = request.initDnsDomains(static_cast<unsigned>(configuration.dnsDomains.size()));
  for (unsigned index = 0; index < domains.size(); ++index) {
    domains.set(index, configuration.dnsDomains[index]);
  }
  auto search =
      request.initSearchDomains(static_cast<unsigned>(configuration.searchDomains.size()));
  for (unsigned index = 0; index < search.size(); ++index) {
    search.set(index, configuration.searchDomains[index]);
  }

  auto configured = request.send().wait();
  if (!configured.ok()) {
    return errnoOf(configured.status(), *state.transport);
  }
  state.name = configured.results().getName().cStr();
  state.index = configured.results().getIndex();
  return 0;
}

int TunnelProvider::signIn(const std::string &url) {
  auto &state = *state_;
  std::lock_guard held(state.configuring);
  if (!state.client) {
    return ENOTCONN;
  }
  auto request = state.client->signInRequest();
  request.setUrl(url.c_str());
  auto told = request.send().wait();
  return told.ok() ? 0 : errnoOf(told.status(), *state.transport);
}

void TunnelProvider::close() {
  auto &state = *state_;
  std::lock_guard held(state.configuring);
  // The service ends a tunnel whose channel has closed, and closes its end of the event, which is
  // what wakes a thread that waits.
  state.client.reset();
  state.transport.reset();
  state.name.clear();
  state.index = 0;
}

const std::string &TunnelProvider::name() const { return state_->name; }
uint32_t TunnelProvider::index() const { return state_->index; }

int TunnelProvider::receive(std::span<uint8_t> packet, size_t &length, base::Deadline deadline) {
  auto &state = *state_;
  std::lock_guard held(state.receiving);
  length = 0;
  if (!state.header) {
    return ENOTCONN;
  }

  auto head = state.header->outgoingHead.load(std::memory_order_acquire);
  while (head == state.outgoingTail) {
    if (deadline == base::Deadline{}) {
      return ETIMEDOUT;
    }
    // Cleared before looking again, so a packet put there meanwhile sets it once more.
    state.event.signal(kTunnelPackets, 0);
    head = state.header->outgoingHead.load(std::memory_order_acquire);
    if (head != state.outgoingTail) {
      break;
    }
    if (auto error = state.wait(kTunnelPackets, deadline)) {
      return error;
    }
    head = state.header->outgoingHead.load(std::memory_order_acquire);
  }

  uint32_t size = 0;
  base::ringRead(state.outgoing, kTunnelRingSize, state.outgoingTail, &size, sizeof(size));
  auto fits = size <= packet.size();
  if (fits) {
    base::ringRead(state.outgoing, kTunnelRingSize, state.outgoingTail + sizeof(size),
                   packet.data(), size);
    length = size;
  }
  state.outgoingTail += tunnelSpace(size);
  state.header->outgoingTail.store(state.outgoingTail, std::memory_order_release);

  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (state.header->outgoingWanted.load(std::memory_order_relaxed) &&
      tunnelRoomy(state.header->outgoingHead.load(std::memory_order_acquire) -
                  state.outgoingTail) &&
      state.header->outgoingWanted.exchange(0, std::memory_order_relaxed)) {
    (void)state.event.signalPeer(0, kTunnelRoom);
  }
  return fits ? 0 : EMSGSIZE;
}

int TunnelProvider::send(std::span<const uint8_t> packet, bool more, base::Deadline deadline) {
  auto &state = *state_;
  std::lock_guard held(state.sending);
  if (!state.header) {
    return ENOTCONN;
  }
  if (packet.empty() || packet.size() > kTunnelMaxMtu) {
    return EMSGSIZE;
  }

  auto size = static_cast<uint32_t>(packet.size());
  auto need = tunnelSpace(size);
  auto fits = [&] {
    auto tail = state.header->incomingTail.load(std::memory_order_acquire);
    return kTunnelRingSize - (state.incomingHead - tail) >= need;
  };
  while (!fits()) {
    state.event.signal(kTunnelRoom, 0);
    state.header->incomingWanted.store(1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (fits()) {
      break;
    }
    // The service may not have been told of what fills the ring.
    if (!state.event.signalPeer(0, kTunnelPackets)) {
      return ENETDOWN;
    }
    if (auto error = state.wait(kTunnelRoom, deadline)) {
      return error;
    }
  }

  base::ringWrite(state.incoming, kTunnelRingSize, state.incomingHead, &size, sizeof(size));
  base::ringWrite(state.incoming, kTunnelRingSize, state.incomingHead + sizeof(size), packet.data(),
                  size);
  state.incomingHead += need;
  state.header->incomingHead.store(state.incomingHead, std::memory_order_release);
  if (!more && !state.event.signalPeer(0, kTunnelPackets)) {
    return ENETDOWN;
  }
  return 0;
}
} // namespace desktop::network
