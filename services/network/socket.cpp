/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sockets
 *   Desktop Network Service
 **********************************************************/
#include "socket.h"

#include "addresses.h"
#include "interface.h"
#include "tunnel.h"

#include <algorithm>
#include <base/error.h>
#include <base/log.h>
#include <base/system/event.h>
#include <base/system/futex.h>
#include <errno.h>
#include <lwip/ip.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/priv/nd6_priv.h>
#include <lwip/priv/tcp_priv.h>
#include <lwip/tcp.h>
#include <lwip/udp.h>

namespace desktop::network {
namespace {
SystemCallError errorOf(int error) { return static_cast<SystemCallError>(error); }

// lwIP's errors as the errno a socket call reports.
int errnoOf(err_t error) {
  switch (error) {
  case ERR_OK:
    return 0;
  case ERR_MEM:
  case ERR_BUF:
    return ENOBUFS;
  case ERR_TIMEOUT:
    return ETIMEDOUT;
  case ERR_RTE:
    return ENETUNREACH;
  case ERR_INPROGRESS:
    return EINPROGRESS;
  case ERR_VAL:
  case ERR_ARG:
    return EINVAL;
  case ERR_WOULDBLOCK:
    return EAGAIN;
  case ERR_USE:
    return EADDRINUSE;
  case ERR_ALREADY:
    return EALREADY;
  case ERR_ISCONN:
    return EISCONN;
  case ERR_CONN:
    return ENOTCONN;
  case ERR_IF:
    return ENETDOWN;
  case ERR_ABRT:
    return ECONNABORTED;
  case ERR_RST:
    return ECONNRESET;
  case ERR_CLSD:
    return ENOTCONN;
  default:
    return EIO;
  }
}

void setEndpoint(::Socket::Endpoint::Builder builder, const ip_addr_t &address, uint16_t port) {
  auto into = builder.initAddress();
  if (IP_IS_V6_VAL(address)) {
    auto bytes = into.initIpv6(16);
    memcpy(bytes.begin(), ip_2_ip6(&address)->addr, 16);
  } else {
    auto bytes = into.initIpv4(4);
    memcpy(bytes.begin(), &ip_2_ip4(&address)->addr, 4);
  }
  builder.setPort(port);
}

// What the client needs to map its pages, and nothing to resize or revoke them.
constexpr auto kClientPageRights = PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                   PagesetRights::kObserve | PagesetRights::kRead |
                                   PagesetRights::kWrite;

// The bits the doorbell waits for on the service's end.
constexpr uint32_t kDoorbellBits = kSocketTransmitted | kSocketConsumed | kSignalPeerClosed;

// The warned_ bit for a refusal to expose a socket.
constexpr uint8_t kWarnedExposing = 1 << 3;

// This machine's addresses and the prefixes its interfaces are on, as they are now: each IPv4
// address's subnet, each IPv6 address's /64, which is how lwIP keeps them, and the prefixes routers
// advertised as on-link. A tunnel's addresses are on no link. `route` is what carries the address
// being asked about into a tunnel, or null.
Surroundings surroundings(const RouteTable::Route *route) {
  Surroundings here;
  netif *each = nullptr;
  NETIF_FOREACH(each) {
    auto linked = !tunnelOf(each);
    if (auto address = *netif_ip4_addr(each); !ip4_addr_isany_val(address)) {
      here.own.push_back(addressOf(address));
      if (linked) {
        ip4_addr_t network;
        ip4_addr_get_network(&network, &address, netif_ip4_netmask(each));
        here.onLink.push_back({addressOf(network), static_cast<unsigned>(__builtin_popcount(
                                                       netif_ip4_netmask(each)->addr))});
      }
    }
    for (int slot = 0; slot < LWIP_IPV6_NUM_ADDRESSES; ++slot) {
      if (ip6_addr_isinvalid(netif_ip6_addr_state(each, slot))) {
        continue;
      }
      auto address = addressOf(*netif_ip6_addr(each, slot));
      here.own.push_back(address);
      if (linked) {
        here.onLink.push_back({address, 64});
      }
    }
  }
  for (int slot = 0; slot < LWIP_ND6_NUM_PREFIXES; ++slot) {
    if (prefix_list[slot].netif && prefix_list[slot].invalidation_timer) {
      here.onLink.push_back({addressOf(prefix_list[slot].prefix), 64});
    }
  }
  here.tunneled = route && route->specific();
  return here;
}

// Whether a pcb bound at `local` and `port` would take what arrives at `address` and `port`.
bool boundAt(const ip_addr_t &local, uint16_t localPort, const ip_addr_t &address, uint16_t port) {
  return (localPort == port) && (IP_IS_V6_VAL(local) == IP_IS_V6_VAL(address)) &&
         (ip_addr_isany_val(local) || ip_addr_eq(&local, &address));
}
} // namespace

// The route the hooks in interface.cpp would choose.
Destination destinationOf(const ip_addr_t &address, const Reach &reach, const ip_addr_t &local) {
  auto converted = addressOf(address);
  const RouteTable::Route *route = nullptr;
  if (const auto *routes = tunnelRoutes()) {
    if (!ip_addr_isany_val(local) && (IP_IS_V6_VAL(local) == IP_IS_V6_VAL(address))) {
      const auto *tunnel = tunnelOf(holderOf(local));
      route = tunnel ? routes->find(converted, tunnel) : nullptr;
    } else if (!providesTunnel(reach)) {
      route = routes->find(converted);
    }
  }
  return classify(converted, surroundings(route));
}

Destination originOf(const ip_addr_t &address) {
  auto converted = addressOf(address);
  const auto *routes = tunnelRoutes();
  const auto *tunnel = tunnelOf(ip_current_input_netif());
  return classify(converted,
                  surroundings(routes && tunnel ? routes->find(converted, tunnel) : nullptr));
}

Socket::Socket(Sockets &table, std::shared_ptr<const Reach> reach, Payer payer, bool ipv6,
               bool datagram)
    : table_(table), stack_(table.stack()), reach_(std::move(reach)), payer_(std::move(payer)),
      ipv6_(ipv6), datagram_(datagram) {}

Socket::~Socket() {
  for (auto *chain : pending_) {
    pbuf_free(chain);
  }

  // Normally closed already; this is for a socket whose start failed partway.
  if (tcp_) {
    detach(tcp_);
    tcp_abort(tcp_);
  }
  if (udp_) {
    udp_remove(udp_);
  }
}

void Socket::start(tcp_pcb *accepted) {
  auto ringSize = datagram_ ? kDatagramRingSize : kStreamRingSize;
  auto size = size_t{kSocketHeaderSize} + 2 * size_t{ringSize};

  // Allocated whole, which costs nothing until a side touches a page, and charged to the client,
  // whose sockets and what it leaves unread in them are then what its page limit and the
  // out-of-memory killer count.
  pages_ = base::Pageset::create(size);
  pages_.alloc(0, size);
  if (payer_) {
    pages_.chargeIfRunning(payer_->handle());
  }
  mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
  auto *base = reinterpret_cast<uint8_t *>(mapping_.map(
      pages_, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0, mapping_.start()));

  header_ = new (base) SocketHeader{};
  ringSize_ = ringSize;
  header_->receiveOffset = kSocketHeaderSize;
  header_->receiveSize = ringSize;
  header_->transmitOffset = kSocketHeaderSize + ringSize;
  header_->transmitSize = ringSize;
  header_->datagram = datagram_ ? 1 : 0;
  receive_ = base + header_->receiveOffset;
  transmit_ = base + header_->transmitOffset;

  handed_.pages = pages_.duplicate(kClientPageRights);

  auto events = base::Event::create();
  event_ = std::move(events.first);
  handed_.event = std::move(events.second);

  auto channels = base::Channel::create();
  handed_.channel = std::move(channels.second);

  server_ =
      std::make_unique<rpc::Socket::Server>(stack_.executor(), std::move(channels.first), *this);

  // The pcb last, so a failure above leaves an accepted one to the caller, which aborts it.
  auto type = ipv6_ ? IPADDR_TYPE_V6 : IPADDR_TYPE_V4;
  if (datagram_) {
    udp_ = udp_new_ip_type(type);
    if (!udp_) {
      throw std::bad_alloc();
    }
    udp_recv(udp_, receivedDatagram, this);
  } else if (accepted) {
    tcp_ = accepted;
    ip_addr_copy(remoteAddress_, accepted->remote_ip);
    remotePort_ = accepted->remote_port;
    attach(tcp_);
    header_->state.store(kSocketConnected, std::memory_order_release);
  } else {
    tcp_ = tcp_new_ip_type(type);
    if (!tcp_) {
      throw std::bad_alloc();
    }
    attach(tcp_);
  }

  server_->onEnded(ended, this);
  server_->start();

  ringing_ = true;
  stack_.executor().spawn(doorbell(shared_from_this()));
  notify(0);
}

void Socket::attach(tcp_pcb *pcb) {
  tcp_arg(pcb, this);
  tcp_recv(pcb, received);
  tcp_sent(pcb, sent);
  tcp_err(pcb, failed);
}

void Socket::detach(tcp_pcb *pcb) {
  tcp_arg(pcb, nullptr);

  // A listening pcb has only an accept callback; lwIP asserts on setting the others.
  if (pcb->state == LISTEN) {
    tcp_accept(pcb, nullptr);
    return;
  }
  tcp_recv(pcb, nullptr);
  tcp_sent(pcb, nullptr);
  tcp_err(pcb, nullptr);
}

// The client's bits change on its end, in the pages, and in what it put in the rings. A ring is
// read here only after the bits are cleared, so a doorbell rung during the work is not lost.
base::Task Socket::doorbell(std::shared_ptr<Socket> self) {
  while (event_.valid()) {
    base::Awaitable rung(stack_.executor(), event_.handle(), kDoorbellBits);
    if (co_await rung != SystemCallError::kSuccess || !event_.valid()) {
      break;
    }

    auto bits = rung.observed();
    event_.signal(kSocketTransmitted | kSocketConsumed, 0);
    consumed();
    transmit();
    if (bits & kSignalPeerClosed) {
      break;
    }
  }

  ringing_ = false;
  finish();
}

void Socket::notify(uint32_t extra) {
  if (!event_.valid()) {
    return;
  }

  // Odd from before the rings are read until the bits are set, so a client clearing a bit it found
  // false knows whether this could have set it again behind it. The fence orders the increment
  // before the loads, as the client's orders its index stores before reading this.
  header_->notifying.fetch_add(1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  (void)event_.signalPeer(0, extra | socketReadiness(*header_));
  header_->notifying.fetch_add(1, std::memory_order_seq_cst);
  if (header_->notifyWaiters.load(std::memory_order_seq_cst)) {
    (void)base::futexWake(reinterpret_cast<int *>(&header_->notifying), SIZE_MAX);
  }
}

void Socket::changeState(uint32_t clear, uint32_t set) {
  auto state = header_->state.load(std::memory_order_relaxed);
  header_->state.store((state & ~clear) | set, std::memory_order_release);
  notify(kSocketReceived | kSocketSent);
}

void Socket::fail(int error) {
  header_->error.store(error, std::memory_order_release);
  changeState(kSocketConnecting, kSocketFailed);
}

void Socket::deliver() {
  if (!header_) {
    return;
  }

  // Shut for receiving: acknowledge and drop, so the peer is not left waiting on a window.
  if (receiveShut_) {
    for (auto *chain : pending_) {
      if (tcp_) {
        tcp_recved(tcp_, chain->tot_len - pendingOffset_);
      }
      pendingOffset_ = 0;
      pbuf_free(chain);
    }
    pending_.clear();
    return;
  }

  auto size = ringSize_;
  auto head = receiveHead_;
  auto start = head;
  while (!pending_.empty()) {
    auto room =
        size - base::ringUsed(head, header_->receiveTail.load(std::memory_order_acquire), size);
    if (!room) {
      break;
    }

    auto *chain = pending_.front();
    auto count = std::min<uint32_t>(room, chain->tot_len - pendingOffset_);

    // At most two runs, either side of the ring's end.
    auto offset = head & (size - 1);
    auto first = std::min(count, size - offset);
    pbuf_copy_partial(chain, receive_ + offset, static_cast<uint16_t>(first), pendingOffset_);
    pbuf_copy_partial(chain, receive_, static_cast<uint16_t>(count - first),
                      static_cast<uint16_t>(pendingOffset_ + first));

    head += count;
    pendingOffset_ = static_cast<uint16_t>(pendingOffset_ + count);
    if (pendingOffset_ == chain->tot_len) {
      pbuf_free(chain);
      pending_.pop_front();
      pendingOffset_ = 0;
    }
  }

  if (head != start) {
    receiveHead_ = head;
    header_->receiveHead.store(head, std::memory_order_release);
  }

  if (finished_ && pending_.empty() &&
      !(header_->state.load(std::memory_order_relaxed) & kSocketReceiveEnded)) {
    changeState(0, kSocketReceiveEnded);
  } else if (head != start) {
    notify(kSocketReceived);
  }
}

void Socket::consumed() {
  // No more than was delivered, whatever the client says it took.
  auto tail = header_->receiveTail.load(std::memory_order_acquire);
  auto taken = std::min(tail - acknowledged_, receiveHead_ - acknowledged_);
  acknowledged_ += taken;

  // The window reopens by what the client took, so the peer never has more in flight than the
  // ring has room for.
  if (tcp_ && taken) {
    while (taken) {
      auto step = std::min<uint32_t>(taken, 0xffff);
      tcp_recved(tcp_, static_cast<uint16_t>(step));
      taken -= step;
    }
    stack_.poke();
  }

  deliver();
}

void Socket::transmit() {
  if (datagram_) {
    transmitDatagrams();
  } else {
    transmitStream();
  }
}

void Socket::transmitStream() {
  auto state = header_->state.load(std::memory_order_relaxed);
  if (!tcp_ || !(state & kSocketConnected)) {
    return;
  }

  auto size = ringSize_;
  auto tail = transmitTail_;
  auto queued = base::ringUsed(header_->transmitHead.load(std::memory_order_acquire), tail, size);
  auto start = tail;
  while (queued) {
    auto room = tcp_sndbuf(tcp_);
    if (!room || tcp_sndqueuelen(tcp_) >= TCP_SND_QUEUELEN - 1) {
      break;
    }

    auto offset = tail & (size - 1);
    auto count = std::min({queued, size - offset, uint32_t{room}});
    auto more = (count < queued) ? TCP_WRITE_FLAG_MORE : 0;
    auto written = tcp_write(tcp_, transmit_ + offset, static_cast<uint16_t>(count),
                             TCP_WRITE_FLAG_COPY | more);
    if (written == ERR_MEM) {
      break;
    }
    if (written != ERR_OK) {
      base::logWarning("A stream send failed (%d).", written);
      break;
    }

    tail += count;
    queued -= count;
  }

  if (tail != start) {
    transmitTail_ = tail;
    header_->transmitTail.store(tail, std::memory_order_release);
    tcp_output(tcp_);
    stack_.poke();
    notify(kSocketSent);
  }

  if (queued) {
    return;
  }

  if (shutdownPending_) {
    shutdownPending_ = false;
    tcp_shutdown(tcp_, 0, 1);
    stack_.poke();
  }

  if (clientGone_) {
    closeStream();
  }
}

void Socket::transmitDatagrams() {
  if (!udp_) {
    return;
  }

  // No more than a full ring's worth of records, however far the client says it wrote.
  auto size = ringSize_;
  auto tail = transmitTail_;
  auto head =
      tail + base::ringUsed(header_->transmitHead.load(std::memory_order_acquire), tail, size);
  auto start = tail;
  while (head != tail) {
    // The length first: a wrap marker is only that, and may be the last 8 bytes of the ring.
    auto offset = tail & (size - 1);
    uint32_t length = 0;
    if (!(offset % kDatagramAlignment)) {
      memcpy(&length, transmit_ + offset, sizeof(length));
    }
    auto wrap = length == kDatagramWrap;

    // A client that broke the format has broken only its own socket. Every step stays within what
    // the client published and moves at least 8 bytes, so the loop ends within a ring.
    auto space = wrap ? size - offset : datagramSpace(length);
    if ((offset % kDatagramAlignment) || (!wrap && length > kMaxDatagram) ||
        space > size - offset || space > head - tail) {
      base::logWarning("A datagram socket's transmit ring is malformed.");
      tail = head;
      break;
    }

    if (wrap) {
      tail += space;
      continue;
    }

    // The length checked above, whatever the client has written there since.
    DatagramRecord record;
    memcpy(&record, transmit_ + offset, sizeof(record));
    record.length = length;

    auto *packet = pbuf_alloc(PBUF_TRANSPORT, static_cast<uint16_t>(record.length), PBUF_RAM);
    if (packet) {
      pbuf_take(packet, transmit_ + offset + sizeof(record), static_cast<uint16_t>(record.length));
      err_t sent = ERR_OK;
      auto refused = false;
      if (record.family) {
        ip_addr_t address{};
        if (record.family == 6) {
          IP_SET_TYPE_VAL(address, IPADDR_TYPE_V6);
          memcpy(ip_2_ip6(&address)->addr, record.address, 16);
          ip6_addr_clear_zone(ip_2_ip6(&address));
        } else {
          IP_SET_TYPE_VAL(address, IPADDR_TYPE_V4);
          memcpy(&ip_2_ip4(&address)->addr, record.address, 4);
        }
        refused = !sendsTo(address, record.port);
        if (!refused) {
          OutsideTunnels guard(providesTunnel(*reach_));
          sent = udp_sendto(udp_, packet, &address, record.port);
        }
      } else {
        // Checked again, since where an address leads changes with the interfaces.
        refused = !sendsTo(udp_->remote_ip, udp_->remote_port);
        if (!refused) {
          OutsideTunnels guard(providesTunnel(*reach_));
          sent = udp_send(udp_, packet);
        }
      }
      pbuf_free(packet);
      if (refused) {
        header_->error.store(EACCES, std::memory_order_release);
      } else if (sent != ERR_OK) {
        header_->error.store(errnoOf(sent), std::memory_order_release);
      }
    } else {
      header_->error.store(ENOBUFS, std::memory_order_release);
    }

    tail += space;
  }

  if (tail != start) {
    transmitTail_ = tail;
    header_->transmitTail.store(tail, std::memory_order_release);
    // Datagrams to this machine are delivered now, while this socket's pcb still says which sandbox
    // they came from: one closing after its last send would otherwise have gone by the time the
    // receiver hears it.
    netif_poll_all();
    stack_.poke();
    notify(kSocketSent);
  }
}

err_t Socket::received(void *state, tcp_pcb *, pbuf *packet, err_t error) {
  auto *socket = static_cast<Socket *>(state);
  if (!socket) {
    if (packet) {
      pbuf_free(packet);
    }
    return ERR_OK;
  }

  if (!packet) {
    socket->finished_ = true;
  } else if (error != ERR_OK) {
    pbuf_free(packet);
    return ERR_OK;
  } else {
    socket->pending_.push_back(packet);
  }

  socket->deliver();
  return ERR_OK;
}

err_t Socket::sent(void *state, tcp_pcb *, uint16_t) {
  if (auto *socket = static_cast<Socket *>(state)) {
    socket->transmitStream();
  }
  return ERR_OK;
}

// The pcb is gone by the time lwIP calls this.
void Socket::failed(void *state, err_t error) {
  auto *socket = static_cast<Socket *>(state);
  if (!socket) {
    return;
  }

  auto connecting = socket->header_->state.load(std::memory_order_relaxed) & kSocketConnecting;

  // A reset answering the handshake is a refusal; giving up on the handshake is a timeout.
  auto code = errnoOf(error);
  if (connecting && error == ERR_RST) {
    code = ECONNREFUSED;
  } else if (connecting && error == ERR_ABRT) {
    code = ETIMEDOUT;
  }
  socket->lost(code);
}

void Socket::lost(int error) {
  tcp_ = nullptr;
  fail(error);
  if (clientGone_) {
    finish();
  }
}

void Socket::unreachable(const ip_addr_t &local, uint16_t localPort, const ip_addr_t &remote,
                         uint16_t remotePort, uint32_t sequence, int error) {
  auto same = [](const ip_addr_t &pcb, const ip_addr_t &quoted) {
    if (IP_IS_V6_VAL(pcb) != IP_IS_V6_VAL(quoted)) {
      return false;
    }
    return IP_IS_V6_VAL(pcb) ? ip6_addr_zoneless_eq(ip_2_ip6(&pcb), ip_2_ip6(&quoted))
                             : ip4_addr_eq(ip_2_ip4(&pcb), ip_2_ip4(&quoted));
  };

  for (auto *pcb = tcp_active_pcbs; pcb; pcb = pcb->next) {
    if ((pcb->local_port != localPort) || (pcb->remote_port != remotePort) ||
        !same(pcb->local_ip, local) || !same(pcb->remote_ip, remote)) {
      continue;
    }

    // Only a sequence number this pcb has sent and not had acknowledged, as Linux checks, which an
    // error forged off the path would have to guess. lwIP sends a SYN numbered `lastack`.
    if ((pcb->state != SYN_SENT) || (pcb->errf != failed) || !pcb->callback_arg ||
        !TCP_SEQ_GEQ(sequence, pcb->lastack) || !TCP_SEQ_LT(sequence, pcb->snd_nxt)) {
      return;
    }

    // Without a reset: the error says nothing would reach the peer.
    auto *socket = static_cast<Socket *>(pcb->callback_arg);
    detach(pcb);
    tcp_abandon(pcb, 0);
    socket->lost(error);
    return;
  }
}

err_t Socket::connected(void *state, tcp_pcb *, err_t) {
  if (auto *socket = static_cast<Socket *>(state)) {
    socket->changeState(kSocketConnecting, kSocketConnected);
    socket->transmitStream();
  }
  return ERR_OK;
}

err_t Socket::accepted(void *state, tcp_pcb *pcb, err_t error) {
  auto *listener = static_cast<Socket *>(state);
  if (!listener || error != ERR_OK || !pcb) {
    return ERR_VAL;
  }

  // A connection from this machine is let in only as joins() says: the connecting pcb, the
  // accepted one's mirror, is a socket's, or the connection is not.
  auto destination = originOf(pcb->remote_ip);
  auto allowed = false;
  if (destination == Destination::kHost) {
    const Socket *connector = nullptr;
    for (auto *each = tcp_active_pcbs; each; each = each->next) {
      if ((each != pcb) && (each->local_port == pcb->remote_port) &&
          (each->remote_port == pcb->local_port) && ip_addr_eq(&each->local_ip, &pcb->remote_ip) &&
          ip_addr_eq(&each->remote_ip, &pcb->local_ip)) {
        connector = static_cast<const Socket *>(each->callback_arg);
        break;
      }
    }
    allowed = joins(connector, listener, *listener, pcb->local_port);
  } else {
    allowed = listener->reaches(pcb->remote_ip, destination);
  }
  if (!allowed) {
    tcp_abort(pcb);
    return ERR_ABRT;
  }

  auto socket = listener->table_.adopt(listener->reach_, listener->payer_, listener->ipv6_, pcb);
  if (!socket) {
    tcp_abort(pcb);
    return ERR_ABRT;
  }

  // Counts against the backlog until the client takes it. See TCP_LISTEN_BACKLOG.
  tcp_backlog_delayed(pcb);
  listener->backlog_.push_back(std::move(socket));
  listener->changeState(0, kSocketAcceptPending);
  return ERR_OK;
}

void Socket::receivedDatagram(void *state, udp_pcb *, pbuf *packet, const ip_addr_t *address,
                              uint16_t port) {
  auto *socket = static_cast<Socket *>(state);
  auto &header = *socket->header_;
  auto size = socket->ringSize_;
  auto head = socket->receiveHead_;
  auto length = uint32_t{packet->tot_len};
  auto need = datagramNeed(head, size, length);
  auto room = size - base::ringUsed(head, header.receiveTail.load(std::memory_order_acquire), size);

  // A datagram with nowhere to go is dropped, as UDP allows; lwIP has already counted it received.
  // So is one from somewhere this socket may not hear from.
  if (socket->receiveShut_ || length > kMaxDatagram || need > room ||
      !socket->hears(*address, port)) {
    pbuf_free(packet);
    return;
  }

  auto offset = head & (size - 1);
  if (need != datagramSpace(length)) {
    auto wrap = kDatagramWrap;
    memcpy(socket->receive_ + offset, &wrap, sizeof(wrap));
    head += size - offset;
    offset = 0;
  }

  DatagramRecord record{};
  record.length = length;
  record.port = port;
  if (IP_IS_V6(address)) {
    record.family = 6;
    memcpy(record.address, ip_2_ip6(address)->addr, 16);
  } else {
    record.family = 4;
    memcpy(record.address, &ip_2_ip4(address)->addr, 4);
  }
  memcpy(socket->receive_ + offset, &record, sizeof(record));
  pbuf_copy_partial(packet, socket->receive_ + offset + sizeof(record), packet->tot_len, 0);
  pbuf_free(packet);

  socket->receiveHead_ = head + datagramSpace(length);
  header.receiveHead.store(socket->receiveHead_, std::memory_order_release);
  socket->notify(kSocketReceived);
}

bool Socket::endpoint(::Socket::Endpoint::Reader from, ip_addr_t &address, uint16_t &port) const {
  address = {};
  port = from.getPort();
  auto given = from.getAddress();
  if (ipv6_ && given.isIpv6() && given.getIpv6().size() == 16) {
    IP_SET_TYPE_VAL(address, IPADDR_TYPE_V6);
    memcpy(ip_2_ip6(&address)->addr, given.getIpv6().begin(), 16);
    ip6_addr_clear_zone(ip_2_ip6(&address));
    return true;
  }
  if (!ipv6_ && given.isIpv4() && given.getIpv4().size() == 4) {
    IP_SET_TYPE_VAL(address, IPADDR_TYPE_V4);
    memcpy(&ip_2_ip4(&address)->addr, given.getIpv4().begin(), 4);
    return true;
  }
  return false;
}

Destination Socket::destinationFrom(const ip_addr_t &address) const {
  auto local = udp_ ? udp_->local_ip : (tcp_ ? tcp_->local_ip : *IP4_ADDR_ANY);
  return destinationOf(address, *reach_, local);
}

bool Socket::reaches(const ip_addr_t &address, Destination destination) {
  if (network::reaches(*reach_, destination, addressOf(address))) {
    return true;
  }
  auto bit = static_cast<uint8_t>(1u << static_cast<unsigned>(destination));
  if (!(warned_ & bit)) {
    warned_ |= bit;
    char text[IPADDR_STRLEN_MAX];
    base::logWarning("%s may not reach %s: it was not given %s.", reach_->application.c_str(),
                     ipaddr_ntoa_r(&address, text, sizeof(text)), scopeFor(destination));
  }
  return false;
}

bool Socket::besides(const Socket *peer, uint16_t port) {
  if (peer && (peer->reach_->sandbox == reach_->sandbox)) {
    return true;
  }
  auto bit = static_cast<uint8_t>(1u << static_cast<unsigned>(Destination::kHost));
  if (!(warned_ & bit)) {
    warned_ |= bit;
    base::logWarning("%s may not reach port %u on this machine, which is another sandbox's.",
                     reach_->application.c_str(), port);
  }
  return false;
}

bool Socket::joins(const Socket *connector, const Socket *listener, Socket &asking, uint16_t port) {
  if (connector && listener && listener->reach_->guests && connector->reach_->local) {
    return true;
  }
  return asking.besides(&asking == connector ? listener : connector, port);
}

bool Socket::exposes(const ip_addr_t &address) {
  if (isLoopback(addressOf(address)) || reach_->local) {
    return true;
  }
  if (!(warned_ & kWarnedExposing)) {
    warned_ |= kWarnedExposing;
    base::logWarning("%s may not take connections or datagrams from the network: it was not given "
                     "network:local.",
                     reach_->application.c_str());
  }
  return false;
}

// Every socket on this machine bound where the datagram goes must be in this sandbox; the service's
// own pcbs are not sockets, and take only replies to what they asked.
bool Socket::sendsTo(const ip_addr_t &address, uint16_t port) {
  auto destination = destinationFrom(address);
  if (destination != Destination::kHost) {
    return reaches(address, destination);
  }
  auto allowed = true;
  for (auto *pcb = udp_pcbs; pcb; pcb = pcb->next) {
    if (boundAt(pcb->local_ip, pcb->local_port, address, port) && (pcb->recv == receivedDatagram) &&
        !besides(static_cast<Socket *>(pcb->recv_arg), port)) {
      allowed = false;
    }
  }
  return allowed;
}

// A datagram from this machine comes from a socket in this sandbox or from the service itself, and
// one whose sender has gone is dropped, since where it came from cannot be told.
bool Socket::hears(const ip_addr_t &address, uint16_t port) {
  auto destination = originOf(address);
  if (destination != Destination::kHost) {
    return reaches(address, destination);
  }
  auto found = false;
  auto allowed = true;
  for (auto *pcb = udp_pcbs; pcb; pcb = pcb->next) {
    if (boundAt(pcb->local_ip, pcb->local_port, address, port)) {
      found = true;
      if ((pcb->recv == receivedDatagram) && !besides(static_cast<Socket *>(pcb->recv_arg), port)) {
        allowed = false;
      }
    }
  }
  return found && allowed;
}

base::rpc::Handled Socket::bind(BindContext context) {
  ip_addr_t address;
  uint16_t port = 0;
  if (!endpoint(context.params().getLocal(), address, port)) {
    context.fail(errorOf(EAFNOSUPPORT));
    co_return;
  }

  // A port of lwIP's choosing is what sending from an unbound socket takes anyway.
  if (port && !exposes(address)) {
    context.fail(errorOf(EACCES));
    co_return;
  }

  err_t bound = ERR_VAL;
  if (udp_) {
    bound = udp_bind(udp_, &address, port);
  } else if (tcp_ && tcp_->state == CLOSED) {
    bound = tcp_bind(tcp_, &address, port);
  }

  if (bound != ERR_OK) {
    context.fail(errorOf(errnoOf(bound)));
    co_return;
  }
  context.reply();
}

base::rpc::Handled Socket::connect(ConnectContext context) {
  ip_addr_t address;
  uint16_t port = 0;
  if (!endpoint(context.params().getRemote(), address, port)) {
    context.fail(errorOf(EAFNOSUPPORT));
    co_return;
  }

  // Datagrams to and from this machine are checked one by one, since what is bound where changes.
  auto destination = destinationFrom(address);
  if ((destination != Destination::kHost) && !reaches(address, destination)) {
    context.fail(errorOf(EACCES));
    co_return;
  }

  // A destination no route reaches fails now, as on other systems, rather than at the first send
  // or after a handshake that never leaves. The route chosen here is a stream's for good, since its
  // packets leave from the address it gives.
  OutsideTunnels guard(providesTunnel(*reach_));
  auto routed = [&](const ip_addr_t &local) {
    ip_addr_t source;
    return (destination == Destination::kHost) || route(local, address, source);
  };

  auto state = header_->state.load(std::memory_order_relaxed);
  if (udp_) {
    if (!routed(udp_->local_ip)) {
      context.fail(errorOf(ENETUNREACH));
      co_return;
    }
    auto connected = udp_connect(udp_, &address, port);
    if (connected != ERR_OK) {
      context.fail(errorOf(errnoOf(connected)));
      co_return;
    }
    changeState(0, kSocketConnected);
    context.reply();
    co_return;
  }

  if (state & kSocketListening) {
    context.fail(errorOf(EINVAL));
    co_return;
  }
  if (state & kSocketConnected) {
    context.fail(errorOf(EISCONN));
    co_return;
  }
  if (state & kSocketConnecting) {
    context.fail(errorOf(EALREADY));
    co_return;
  }
  if (!tcp_) {
    // A failed connection cannot be tried again; a new socket can.
    context.fail(errorOf(EINVAL));
    co_return;
  }

  // A listener this socket may not join is as good as none. Accepting checks again, for one that
  // took the port since.
  if (destination == Destination::kHost) {
    for (auto *listener = tcp_listen_pcbs.listen_pcbs; listener; listener = listener->next) {
      if (boundAt(listener->local_ip, listener->local_port, address, port) &&
          !joins(this, static_cast<const Socket *>(listener->callback_arg), *this, port)) {
        context.fail(errorOf(ECONNREFUSED));
        co_return;
      }
    }
  }

  if (!routed(tcp_->local_ip)) {
    context.fail(errorOf(ENETUNREACH));
    co_return;
  }
  auto started = tcp_connect(tcp_, &address, port, connected);
  if (started != ERR_OK) {
    context.fail(errorOf(errnoOf(started)));
    co_return;
  }

  ip_addr_copy(remoteAddress_, address);
  remotePort_ = port;
  changeState(0, kSocketConnecting);
  stack_.poke();
  context.reply();
}

base::rpc::Handled Socket::listen(ListenContext context) {
  auto state = header_->state.load(std::memory_order_relaxed);
  if (datagram_) {
    context.fail(errorOf(EOPNOTSUPP));
    co_return;
  }
  if (state & kSocketListening) {
    context.reply();
    co_return;
  }
  if (!tcp_ || (state & (kSocketConnecting | kSocketConnected))) {
    context.fail(errorOf(EINVAL));
    co_return;
  }

  // An unbound socket listens on every address, at a port of lwIP's choosing, as on other systems.
  if (!exposes(tcp_->local_port ? tcp_->local_ip : *(ipv6_ ? IP6_ADDR_ANY : IP4_ADDR_ANY))) {
    context.fail(errorOf(EACCES));
    co_return;
  }
  if (!tcp_->local_port) {
    if (auto bound = tcp_bind(tcp_, ipv6_ ? IP6_ADDR_ANY : IP4_ADDR_ANY, 0); bound != ERR_OK) {
      context.fail(errorOf(errnoOf(bound)));
      co_return;
    }
  }

  auto backlog = std::clamp<uint32_t>(context.params().getBacklog(), 1, TCP_DEFAULT_LISTEN_BACKLOG);
  err_t error = ERR_OK;
  auto *listening = tcp_listen_with_backlog_and_err(tcp_, static_cast<uint8_t>(backlog), &error);
  if (!listening) {
    context.fail(errorOf(errnoOf(error)));
    co_return;
  }

  // lwIP freed the old pcb and returned a smaller one for listening.
  tcp_ = listening;
  tcp_arg(tcp_, this);
  tcp_accept(tcp_, accepted);
  changeState(0, kSocketListening);
  context.reply();
}

base::rpc::Handled Socket::accept(AcceptContext context) {
  if (!(header_->state.load(std::memory_order_relaxed) & kSocketListening)) {
    context.fail(errorOf(EINVAL));
    co_return;
  }
  if (backlog_.empty()) {
    context.fail(SystemCallError::kNotReady);
    co_return;
  }

  auto socket = std::move(backlog_.front());
  backlog_.pop_front();
  if (socket->tcp_) {
    tcp_backlog_accepted(socket->tcp_);
  }

  if (backlog_.empty()) {
    auto state = header_->state.load(std::memory_order_relaxed);
    header_->state.store(state & ~kSocketAcceptPending, std::memory_order_release);
    (void)event_.signalPeer(base::kReadinessReadable, 0);
  }

  auto &handed = socket->handed();
  setEndpoint(context.results().initRemote(), socket->remoteAddress(), socket->remotePort());
  context.handles.socket = std::move(handed.channel);
  context.handles.pages = std::move(handed.pages);
  context.handles.event = std::move(handed.event);
  context.reply();
}

base::rpc::Handled Socket::shutdown(ShutdownContext context) {
  auto state = header_->state.load(std::memory_order_relaxed);
  if (!datagram_ && !(state & (kSocketConnected | kSocketFailed))) {
    context.fail(errorOf(ENOTCONN));
    co_return;
  }

  uint32_t set = 0;
  if (context.params().getReceive()) {
    receiveShut_ = true;
    set |= kSocketReceiveEnded;
  }
  if (context.params().getSend()) {
    shutdownPending_ = !datagram_;
    set |= kSocketSendClosed;
  }

  changeState(0, set);
  deliver();
  if (shutdownPending_) {
    transmitStream();
  }
  context.reply();
}

base::rpc::Handled Socket::names(NamesContext context) {
  ip_addr_t local{};
  uint16_t localPort = 0;
  bool connected = false;
  if (udp_) {
    ip_addr_copy(local, udp_->local_ip);
    localPort = udp_->local_port;
    if (udp_->flags & UDP_FLAGS_CONNECTED) {
      ip_addr_copy(remoteAddress_, udp_->remote_ip);
      remotePort_ = udp_->remote_port;
      connected = true;

      // An unbound socket sends from the address its route gives, which is what it is named by,
      // as on other systems. lwIP chooses it for each datagram, so it follows address changes.
      ip_addr_t source;
      OutsideTunnels guard(providesTunnel(*reach_));
      if (ip_addr_isany_val(local) && route(local, remoteAddress_, source)) {
        ip_addr_copy(local, source);
      }
    }
  } else if (tcp_) {
    ip_addr_copy(local, tcp_->local_ip);
    localPort = tcp_->local_port;
    connected = header_->state.load(std::memory_order_relaxed) & kSocketConnected;
  }

  // An unbound IPv6 pcb reports an IPv4 zero address; give the family the socket has.
  if (ipv6_ && !IP_IS_V6_VAL(local)) {
    ip_addr_copy(local, *IP6_ADDR_ANY);
  }

  setEndpoint(context.results().initLocal(), local, localPort);
  setEndpoint(context.results().initRemote(), remoteAddress_, remotePort_);
  context.results().setConnected(connected);
  context.reply();
  co_return;
}

base::rpc::Handled Socket::setOption(SetOptionContext context) {
  auto on = context.params().getValue() != 0;
  auto option = context.params().getOption();
  auto flag = [&](auto *pcb, uint8_t bit) {
    if (on) {
      ip_set_option(pcb, bit);
    } else {
      ip_reset_option(pcb, bit);
    }
  };

  if (option == ::Socket::Option::REUSE_ADDRESS && (tcp_ || udp_)) {
    if (tcp_) {
      flag(tcp_, SOF_REUSEADDR);
    } else {
      flag(udp_, SOF_REUSEADDR);
    }
  } else if (option == ::Socket::Option::KEEP_ALIVE && tcp_) {
    flag(tcp_, SOF_KEEPALIVE);
  } else if (option == ::Socket::Option::NO_DELAY && tcp_ && tcp_->state != LISTEN) {
    if (on) {
      tcp_nagle_disable(tcp_);
    } else {
      tcp_nagle_enable(tcp_);
    }
  } else if (option == ::Socket::Option::BROADCAST && udp_) {
    flag(udp_, SOF_BROADCAST);
  } else if (option == ::Socket::Option::TRAFFIC_CLASS && (tcp_ || udp_)) {
    // lwIP writes one value into either header: the IPv4 type of service or the IPv6 traffic
    // class.
    auto value = context.params().getValue();
    if (value < 0 || value > 255) {
      context.fail(errorOf(EINVAL));
      co_return;
    }
    if (tcp_) {
      tcp_->tos = static_cast<uint8_t>(value);
    } else {
      udp_->tos = static_cast<uint8_t>(value);
    }
  } else {
    context.fail(
        errorOf(datagram_ == (option == ::Socket::Option::BROADCAST) ? EINVAL : ENOPROTOOPT));
    co_return;
  }
  context.reply();
}

base::rpc::Handled Socket::getOption(GetOptionContext context) {
  int32_t value = 0;
  auto option = context.params().getOption();
  if (option == ::Socket::Option::REUSE_ADDRESS && (tcp_ || udp_)) {
    value = tcp_ ? ip_get_option(tcp_, SOF_REUSEADDR) : ip_get_option(udp_, SOF_REUSEADDR);
  } else if (option == ::Socket::Option::KEEP_ALIVE && tcp_) {
    value = ip_get_option(tcp_, SOF_KEEPALIVE);
  } else if (option == ::Socket::Option::NO_DELAY && tcp_ && tcp_->state != LISTEN) {
    value = tcp_nagle_disabled(tcp_);
  } else if (option == ::Socket::Option::BROADCAST && udp_) {
    value = ip_get_option(udp_, SOF_BROADCAST);
  } else if (option == ::Socket::Option::TRAFFIC_CLASS && (tcp_ || udp_)) {
    context.results().setValue(tcp_ ? tcp_->tos : udp_->tos);
    context.reply();
    co_return;
  } else {
    context.fail(
        errorOf(datagram_ == (option == ::Socket::Option::BROADCAST) ? EINVAL : ENOPROTOOPT));
    co_return;
  }
  context.results().setValue(value ? 1 : 0);
  context.reply();
}

void Socket::ended(void *state) { static_cast<Socket *>(state)->close(); }

void Socket::close() {
  clientGone_ = true;

  // Connections nobody took. Their clients' handles go with them, which ends their servers too.
  for (auto &waiting : backlog_) {
    if (waiting->tcp_) {
      detach(waiting->tcp_);
      tcp_abort(waiting->tcp_);
      waiting->tcp_ = nullptr;
    }
    waiting->handed_ = {};
  }
  backlog_.clear();

  if (udp_) {
    transmitDatagrams();
    udp_remove(udp_);
    udp_ = nullptr;
  }

  if (tcp_) {
    if (tcp_->state == LISTEN) {
      detach(tcp_);
      tcp_close(tcp_);
      tcp_ = nullptr;
    } else if (!(header_->state.load(std::memory_order_relaxed) & kSocketConnected)) {
      closeStream();
    } else {
      // What the client read before closing, so the window is right when the close decides
      // whether unread data calls for a reset. Then what it sent goes out first, and the transmit
      // path closes the pcb once the ring is empty.
      consumed();
      transmitStream();
    }
  }

  finish();
}

void Socket::closeStream() {
  if (!tcp_) {
    return;
  }

  // Unread data makes lwIP reset rather than close, as other systems do.
  detach(tcp_);
  if (tcp_close(tcp_) != ERR_OK) {
    tcp_abort(tcp_);
  }
  tcp_ = nullptr;
  stack_.poke();
  finish();
}

void Socket::finish() {
  if (!clientGone_ || tcp_ || udp_ || removed_) {
    return;
  }

  // The doorbell ends once the event closes.
  if (ringing_) {
    event_ = {};
    return;
  }

  removed_ = true;
  table_.remove(this);
}

SystemCallError Sockets::open(std::shared_ptr<const Reach> reach, Socket::Payer payer, bool ipv6,
                              bool datagram, Handed &handed) {
  try {
    auto socket =
        std::make_shared<Socket>(*this, std::move(reach), std::move(payer), ipv6, datagram);
    socket->start(nullptr);
    handed = std::move(socket->handed());
    sockets_.push_back(std::move(socket));
    return SystemCallError::kSuccess;
  } catch (const std::exception &thrown) {
    base::logWarning("A socket could not be created: %s.", thrown.what());
    return base::errorOf(thrown);
  }
}

std::shared_ptr<Socket> Sockets::adopt(std::shared_ptr<const Reach> reach, Socket::Payer payer,
                                       bool ipv6, tcp_pcb *accepted) {
  try {
    auto socket = std::make_shared<Socket>(*this, std::move(reach), std::move(payer), ipv6, false);
    socket->start(accepted);
    sockets_.push_back(socket);
    return socket;
  } catch (const std::exception &thrown) {
    base::logWarning("An accepted connection could not be given a socket: %s.", thrown.what());
    return nullptr;
  }
}

void Sockets::remove(Socket *socket) { stack_.executor().spawn(removeLater(socket)); }

base::Task Sockets::removeLater(Socket *socket) {
  std::erase_if(sockets_, [&](const auto &held) { return held.get() == socket; });
  co_return;
}

namespace {
TcpOrder order;
} // namespace

const TcpOrder &tcpOrder() { return order; }
} // namespace desktop::network

extern "C" err_t desktopTcpInput(const tcp_pcb *pcb, const tcp_hdr *header, const pbuf *packet) {
  using desktop::network::order;
  if (pcb->state < ESTABLISHED || pcb->state == TIME_WAIT || !packet->tot_len) {
    return ERR_OK;
  }

  if (TCP_SEQ_GT(header->seqno, pcb->rcv_nxt)) {
    ++order.outOfOrder;
    if (!pcb->ooseq) {
      ++order.gaps;
    }
  } else if (TCP_SEQ_LEQ(header->seqno + packet->tot_len, pcb->rcv_nxt)) {
    ++order.duplicates;
  }
  return ERR_OK;
}
