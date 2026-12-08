/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The TCP/IP stack
 *   Desktop Network Service
 **********************************************************/
#include "stack.h"

#include "interface.h"
#include "socket.h"
#include "timeouts.h"
#include "tunnel.h"

#include <base/log.h>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <errno.h>
#include <iterator>
#include <lwip/def.h>
#include <lwip/inet_chksum.h>
#include <lwip/init.h>
#include <lwip/ip4.h>
#include <lwip/ip6_addr.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/priv/tcp_priv.h>
#include <lwip/prot/icmp.h>
#include <lwip/prot/icmp6.h>
#include <lwip/prot/ip4.h>
#include <lwip/prot/ip6.h>
#include <lwip/prot/nd6.h>
#include <lwip/raw.h>
#include <string>
#include <unistd.h>

namespace {
uint64_t microseconds() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return uint64_t(now.tv_sec) * 1'000'000 + uint64_t(now.tv_nsec) / 1000;
}

// The bytes an echo request carries after its header.
constexpr size_t kEchoPayload = 32;
} // namespace

extern "C" {
// lwIP's clock, in milliseconds. It wraps after 49 days, which lwIP's timeout arithmetic allows.
u32_t sys_now(void) { return static_cast<u32_t>(microseconds() / 1000); }

void desktopLwipDiagnostic(const char *format, ...) {
  char line[256];
  va_list arguments;
  va_start(arguments, format);
  vsnprintf(line, sizeof(line), format, arguments);
  va_end(arguments);
  desktop::base::logDebug("lwIP: %s", line);
}

void desktopLwipAssert(const char *message, const char *file, int line) {
  desktop::base::logError("lwIP assertion at %s:%d: %s", file, line, message);
  abort();
}

uint32_t desktopLwipRandom(void) {
  uint32_t value = 0;
  if (getentropy(&value, sizeof(value))) {
    abort();
  }
  return value;
}
}

namespace desktop::network {

struct Stack::Echo {
  uint16_t sequence = 0;
  uint64_t sent = 0;
  uint64_t answered = 0;
  bool finished = false;
  std::coroutine_handle<> waiter;
};

namespace {
// Takes echo replies addressed to the service's identifier and leaves everything else to lwIP's own
// ICMP handling, which answers requests. `headerLength` is where the ICMP message starts.
u8_t receivedEcho(Stack &stack, pbuf *packet, uint16_t headerLength, uint8_t replyType) {
  icmp_echo_hdr echo;
  if (pbuf_copy_partial(packet, &echo, sizeof(echo), headerLength) != sizeof(echo) ||
      echo.type != replyType || echo.code) {
    return 0;
  }

  if (!stack.answer(lwip_ntohs(echo.id), lwip_ntohs(echo.seqno))) {
    return 0;
  }

  pbuf_free(packet);
  return 1;
}

uint16_t get16(const uint8_t *at) { return static_cast<uint16_t>((at[0] << 8) | at[1]); }

uint32_t get32(const uint8_t *at) {
  return (uint32_t{at[0]} << 24) | (uint32_t{at[1]} << 16) | (uint32_t{at[2]} << 8) | at[3];
}

// The errno a connection being made fails with for each code of an ICMP Destination Unreachable,
// as Linux has them, or zero for one that ends nothing: fragmentation needed is lwIP's path MTU
// matter.
constexpr int kUnreachable[] = {
    ENETUNREACH,  EHOSTUNREACH, ENOPROTOOPT, ECONNREFUSED, 0,           EOPNOTSUPP,   ENETUNREACH,
    EHOSTDOWN,    ENONET,       ENETUNREACH, EHOSTUNREACH, ENETUNREACH, EHOSTUNREACH, EHOSTUNREACH,
    EHOSTUNREACH, EHOSTUNREACH,
};

// The same for ICMPv6's codes: no route, administratively prohibited, beyond the source's scope,
// address unreachable, port unreachable, failed policy and rejected route.
constexpr int kUnreachable6[] = {
    ENETUNREACH, EACCES, EHOSTUNREACH, EHOSTUNREACH, ECONNREFUSED, EACCES, EACCES,
};

// Ends the connection being made whose SYN an ICMP error quotes: `quoted` is the first eight bytes
// of its TCP header, and the addresses are the ones it was sent with.
void quotedSyn(const ip_addr_t &local, const ip_addr_t &remote, const uint8_t *quoted, int error) {
  Socket::unreachable(local, get16(quoted), remote, get16(quoted + 2), get32(quoted + 4), error);
}

// An ICMP Destination Unreachable ends the connection being made that it quotes, rather than
// leaving it to time out: a host that refuses the connection, or a network with no route to the
// peer, is told at once. `headerLength` is where the ICMP message starts. lwIP's own ICMP handling
// still sees the message, and ignores it.
void receivedUnreachable(pbuf *packet, uint16_t headerLength) {
  // The type, the code, the checksum and four unused bytes, then as much of the packet as fits.
  constexpr size_t kHeader = 8;
  uint8_t kind[2] = {};
  if ((packet->tot_len < headerLength + kHeader + IP_HLEN + 8) ||
      (pbuf_copy_partial(packet, kind, 2, headerLength) != 2) || (kind[0] != ICMP_DUR) ||
      (kind[1] >= std::size(kUnreachable)) || !kUnreachable[kind[1]]) {
    return;
  }
  std::vector<uint8_t> message(packet->tot_len - headerLength);
  if ((pbuf_copy_partial(packet, message.data(), static_cast<u16_t>(message.size()),
                         headerLength) != message.size()) ||
      inet_chksum(message.data(), static_cast<u16_t>(message.size()))) {
    return;
  }

  const auto *inner = &message[kHeader];
  size_t innerLength = size_t{inner[0] & 0x0fu} * 4;
  if ((inner[0] >> 4) != 4 || innerLength < IP_HLEN || kHeader + innerLength + 8 > message.size() ||
      inner[9] != IP_PROTO_TCP) {
    return;
  }

  ip_addr_t local{};
  ip_addr_t remote{};
  IP_SET_TYPE_VAL(local, IPADDR_TYPE_V4);
  IP_SET_TYPE_VAL(remote, IPADDR_TYPE_V4);
  memcpy(&ip_2_ip4(&local)->addr, inner + 12, 4);
  memcpy(&ip_2_ip4(&remote)->addr, inner + 16, 4);
  quotedSyn(local, remote, inner + innerLength, kUnreachable[message[1]]);
}

u8_t receivedIcmp(void *state, raw_pcb *, pbuf *packet, const ip_addr_t *) {
  if (packet->len < IP_HLEN) {
    return 0;
  }

  auto header = static_cast<const ip_hdr *>(packet->payload);
  receivedUnreachable(packet, IPH_HL_BYTES(header));
  return receivedEcho(*static_cast<Stack *>(state), packet, IPH_HL_BYTES(header), ICMP_ER);
}

// The ICMPv6 message after a packet's fixed header, put behind the pseudo-header of the addresses,
// the length and the next header that its checksum covers, if the checksum holds. A raw socket sees
// the packet before lwIP has checked it.
bool summedIcmp6(pbuf *packet, ip6_hdr &header, std::vector<uint8_t> &summed) {
  if (pbuf_copy_partial(packet, &header, IP6_HLEN, 0) != IP6_HLEN) {
    return false;
  }
  size_t length = IP6H_PLEN(&header);
  if ((IP6_HLEN + length > packet->tot_len) || (40 + length > 0xffff)) {
    return false;
  }
  summed.assign(40 + length, 0);
  memcpy(&summed[0], &header.src, 16);
  memcpy(&summed[16], &header.dest, 16);
  summed[34] = static_cast<uint8_t>(length >> 8);
  summed[35] = static_cast<uint8_t>(length);
  summed[39] = IP6_NEXTH_ICMP6;
  pbuf_copy_partial(packet, &summed[40], static_cast<u16_t>(length), IP6_HLEN);
  return !inet_chksum(summed.data(), static_cast<u16_t>(summed.size()));
}

// receivedUnreachable's counterpart for an ICMPv6 Destination Unreachable.
void receivedUnreachable6(pbuf *packet) {
  ip6_hdr header;
  std::vector<uint8_t> summed;
  constexpr size_t kHeader = 8;
  if (!summedIcmp6(packet, header, summed) || summed.size() < 40 + kHeader + IP6_HLEN + 8) {
    return;
  }

  const auto *message = &summed[40];
  if (message[0] != ICMP6_TYPE_DUR || message[1] >= std::size(kUnreachable6)) {
    return;
  }

  // What this machine sends a SYN in carries no extension headers.
  const auto *inner = &message[kHeader];
  if ((inner[0] >> 4) != 6 || inner[6] != IP6_NEXTH_TCP) {
    return;
  }

  ip_addr_t local{};
  ip_addr_t remote{};
  IP_SET_TYPE_VAL(local, IPADDR_TYPE_V6);
  IP_SET_TYPE_VAL(remote, IPADDR_TYPE_V6);
  memcpy(ip_2_ip6(&local)->addr, inner + 8, 16);
  memcpy(ip_2_ip6(&remote)->addr, inner + 24, 16);
  ip6_addr_clear_zone(ip_2_ip6(&local));
  ip6_addr_clear_zone(ip_2_ip6(&remote));
  quotedSyn(local, remote, inner + IP6_HLEN, kUnreachable6[message[1]]);
}

// Reads the DNS servers a router advertisement's RDNSS options name (RFC 8106) and gives them to
// the interface it arrived on. lwIP handles the rest of the advertisement after this; its own
// RDNSS support feeds only its resolver, which is not built. The raw socket sees the packet before
// lwIP has checked it, so this checks what RFC 4861 asks of an advertisement itself.
void receivedAdvertisement(pbuf *packet) {
  auto *netif = ip_current_input_netif();
  if (!netif || !netif->state || !(netif->flags & NETIF_FLAG_ETHARP)) {
    return;
  }

  ip6_hdr header;
  std::vector<uint8_t> summed;
  if (!summedIcmp6(packet, header, summed) || IP6H_HOPLIM(&header) != 255 ||
      !ip6_addr_islinklocal(ip6_current_src_addr())) {
    return;
  }

  auto length = summed.size() - 40;
  const auto *message = &summed[40];
  if (length < sizeof(ra_header) || message[1]) {
    return;
  }

  std::vector<std::pair<ip6_addr_t, uint32_t>> servers;
  for (size_t offset = sizeof(ra_header); offset + 2 <= length;) {
    size_t size = size_t{message[offset + 1]} * 8;
    if (!size || offset + size > length) {
      return;
    }
    if (message[offset] == ND6_OPTION_TYPE_RDNSS && size >= 24) {
      auto lifetime = get32(&message[offset + 4]);
      for (size_t at = offset + 8; at + 16 <= offset + size; at += 16) {
        ip6_addr_t server;
        memcpy(server.addr, &message[at], 16);
        ip6_addr_clear_zone(&server);
        ip6_addr_assign_zone(&server, IP6_UNKNOWN, netif);
        servers.emplace_back(server, lifetime);
      }
    }
    offset += size;
  }

  if (!servers.empty()) {
    static_cast<Interface *>(netif->state)->advertisedDns(servers);
  }
}

// IPv6 packets reach a raw socket with their fixed header. An echo reply, a router advertisement
// or a Destination Unreachable carries no extension headers, so anything else is none of them.
u8_t receivedIcmp6(void *state, raw_pcb *, pbuf *packet, const ip_addr_t *) {
  if (packet->len < IP6_HLEN + 1 ||
      IP6H_NEXTH(static_cast<const ip6_hdr *>(packet->payload)) != IP6_NEXTH_ICMP6) {
    return 0;
  }

  auto type = static_cast<const uint8_t *>(packet->payload)[IP6_HLEN];
  if (type == ICMP6_TYPE_RA) {
    receivedAdvertisement(packet);
    return 0;
  }
  if (type == ICMP6_TYPE_DUR) {
    receivedUnreachable6(packet);
    return 0;
  }

  return receivedEcho(*static_cast<Stack *>(state), packet, IP6_HLEN, ICMP6_TYPE_EREP);
}

// Resumes an echo's handler once, whichever of its reply and its deadline comes first.
void finish(base::Executor &executor, Stack::Echo &echo) {
  if (!echo.finished) {
    echo.finished = true;
    if (echo.waiter) {
      executor.ready(std::exchange(echo.waiter, {}));
    }
  }
}

base::Task expire(base::Executor &executor, std::shared_ptr<Stack::Echo> echo, uint64_t timeout) {
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::microseconds(timeout));
  (void)co_await base::Awaitable(executor, timer.handle());
  finish(executor, *echo);
}

struct Finished {
  Stack::Echo &echo;
  bool await_ready() const noexcept { return echo.finished; }
  void await_suspend(std::coroutine_handle<> waiter) { echo.waiter = waiter; }
  void await_resume() const noexcept {}
};
} // namespace

namespace {
// lwIP's callbacks carry no state of their own, and there is one stack per process.
Stack *theStack = nullptr;
NETIF_DECLARE_EXT_CALLBACK(netifChanges)

// Lowercase, as RFC 5952 recommends; lwIP writes capitals.
std::string text(const ip6_addr_t &address) {
  char buffer[IP6ADDR_STRLEN_MAX];
  std::string written = ip6addr_ntoa_r(&address, buffer, sizeof(buffer)) ? buffer : "?";
  for (auto &character : written) {
    character = static_cast<char>(tolower(static_cast<unsigned char>(character)));
  }
  return written;
}

// Every change to any netif advances the configuration's generation. A device's IPv6 addresses are
// logged here as they become usable, since autoconfiguration has no other moment to report them at.
void netifChanged(netif *netif, netif_nsc_reason_t reason, const netif_ext_callback_args_t *args) {
  if ((reason & LWIP_NSC_IPV6_ADDR_STATE_CHANGED) && args) {
    auto slot = args->ipv6_addr_state_changed.addr_index;
    auto before = args->ipv6_addr_state_changed.old_state;
    auto *interface = interfaceOf(netif);
    if (interface && ip6_addr_isvalid(netif_ip6_addr_state(netif, slot)) &&
        !ip6_addr_isvalid(before)) {
      base::logInfo("%s has %s.", interface->name().c_str(),
                    text(*netif_ip6_addr(netif, slot)).c_str());
    }
  }

  if (theStack) {
    theStack->changed();
  }
}
} // namespace

Stack::Stack(base::Executor &executor)
    : executor_(executor), timer_(base::Timer::create()), changes_(executor) {
  lwip_init();
  theStack = this;
  netif_add_ext_callback(&netifChanges, netifChanged);

  icmp_ = raw_new_ip_type(IPADDR_TYPE_V4, IP_PROTO_ICMP);
  icmp6_ = raw_new_ip_type(IPADDR_TYPE_V6, IP6_NEXTH_ICMP6);
  if (!icmp_ || !icmp6_) {
    throw std::bad_alloc();
  }
  raw_recv(icmp_, receivedIcmp, this);
  raw_recv(icmp6_, receivedIcmp6, this);

  // ICMPv6's checksum covers a pseudo-header only the IP layer knows, so lwIP fills it in.
  icmp6_->chksum_reqd = 1;
  icmp6_->chksum_offset = 2;
  echoIdentifier_ = static_cast<uint16_t>(desktopLwipRandom());

  executor_.spawn(timers());
}

void Stack::poke() { timer_.setAfter(std::chrono::microseconds(0)); }

void Stack::changed() {
  if (!++generation_) {
    ++generation_;
  }
  changes_.notify();
}

void Stack::chooseDefault() {
  netif *chosen = nullptr;
  netif *candidate = nullptr;
  NETIF_FOREACH(candidate) {
    if (!(candidate->flags & NETIF_FLAG_ETHARP) || ip4_addr_isany_val(*netif_ip4_addr(candidate)) ||
        !netif_is_link_up(candidate)) {
      continue;
    }
    auto routed = !ip4_addr_isany_val(*netif_ip4_gw(candidate));
    auto chosenRouted = chosen && !ip4_addr_isany_val(*netif_ip4_gw(chosen));
    if (!chosen || (routed && !chosenRouted) ||
        (routed == chosenRouted && preferredRoute(candidate, chosen))) {
      chosen = candidate;
    }
  }

  if (chosen != netif_default) {
    netif_set_default(chosen);
    changed();
  }
}

void Stack::resumeTcp(const netif &netif, const std::function<bool()> &room) {
  std::vector<tcp_pcb *> waiting;
  for (auto *pcb = tcp_active_pcbs; pcb; pcb = pcb->next) {
    if ((pcb->flags & (TF_NAGLEMEMERR | TF_ACK_NOW)) &&
        (ip_route(&pcb->local_ip, &pcb->remote_ip) == &netif)) {
      waiting.push_back(pcb);
    }
  }
  if (waiting.empty()) {
    return;
  }

  auto first = resumed_++ % waiting.size();
  for (size_t index = 0; index < waiting.size() && room(); ++index) {
    tcp_output(waiting[(first + index) % waiting.size()]);
  }
  poke();
}

base::Task Stack::timers() {
  for (;;) {
    runTimeouts(base::MonotonicClock::now());

    // After the timeouts, so loopback traffic one queued is delivered now rather than at the next
    // wake, which may be a second away.
    netif_poll_all();

    timer_.set(nextTimeout(base::MonotonicClock::now()));
    (void)co_await base::Awaitable(executor_, timer_.handle());
  }
}

base::Async<SystemCallError> Stack::echo(const ip_addr_t &destination, uint64_t timeout,
                                         bool outside, uint64_t &roundTrip) {
  auto version6 = IP_IS_V6_VAL(destination);
  auto packet = pbuf_alloc(PBUF_IP, sizeof(icmp_echo_hdr) + kEchoPayload, PBUF_RAM);
  if (!packet) {
    co_return SystemCallError::kNoMemory;
  }

  auto record = std::make_shared<Echo>();
  record->sequence = ++echoSequence_;

  auto header = static_cast<icmp_echo_hdr *>(packet->payload);
  header->type = version6 ? ICMP6_TYPE_EREQ : ICMP_ECHO;
  header->code = 0;
  header->chksum = 0;
  header->id = lwip_htons(echoIdentifier_);
  header->seqno = lwip_htons(record->sequence);
  auto payload = reinterpret_cast<uint8_t *>(header + 1);
  for (size_t index = 0; index < kEchoPayload; ++index) {
    payload[index] = static_cast<uint8_t>(index);
  }
  if (!version6) {
    header->chksum = inet_chksum(header, packet->len);
  }

  record->sent = microseconds();
  err_t sent = ERR_OK;
  {
    OutsideTunnels guard(outside);
    sent = raw_sendto(version6 ? icmp6_ : icmp_, packet, &destination);
  }
  pbuf_free(packet);
  poke();

  if (sent == ERR_RTE) {
    co_return SystemCallError::kNotFound;
  }

  if (sent != ERR_OK) {
    co_return SystemCallError::kUnexpected;
  }

  echoes_.push_back(record);
  executor_.spawn(expire(executor_, record, timeout));
  co_await Finished{*record};
  std::erase(echoes_, record);

  if (!record->answered) {
    co_return SystemCallError::kTimedOut;
  }

  roundTrip = record->answered - record->sent;
  co_return SystemCallError::kSuccess;
}

bool Stack::answer(uint16_t identifier, uint16_t sequence) {
  if (identifier != echoIdentifier_) {
    return false;
  }

  for (auto &echo : echoes_) {
    if (echo->sequence == sequence && !echo->finished) {
      echo->answered = microseconds();
      finish(executor_, *echo);
      return true;
    }
  }

  return false;
}
} // namespace desktop::network
