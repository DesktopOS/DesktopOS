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

#include <base/log.h>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <lwip/def.h>
#include <lwip/inet_chksum.h>
#include <lwip/init.h>
#include <lwip/ip4.h>
#include <lwip/ip6_addr.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/prot/icmp.h>
#include <lwip/prot/icmp6.h>
#include <lwip/prot/ip4.h>
#include <lwip/prot/ip6.h>
#include <lwip/prot/nd6.h>
#include <lwip/raw.h>
#include <lwip/timeouts.h>
#include <string>
#include <unistd.h>

namespace {
uint64_t microseconds() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return uint64_t(now.tv_sec) * 1'000'000 + uint64_t(now.tv_nsec) / 1000;
}

// The longest the timer task sleeps when lwIP reports no timeout sooner. Loopback traffic queued by
// a timeout is delivered at the next wake, so this also bounds that.
constexpr uint64_t kLongestSleep = 250'000;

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

u8_t receivedIcmp(void *state, raw_pcb *, pbuf *packet, const ip_addr_t *) {
  if (packet->len < IP_HLEN) {
    return 0;
  }

  auto header = static_cast<const ip_hdr *>(packet->payload);
  return receivedEcho(*static_cast<Stack *>(state), packet, IPH_HL_BYTES(header), ICMP_ER);
}

uint32_t get32(const uint8_t *at) {
  return (uint32_t{at[0]} << 24) | (uint32_t{at[1]} << 16) | (uint32_t{at[2]} << 8) | at[3];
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
  if (pbuf_copy_partial(packet, &header, IP6_HLEN, 0) != IP6_HLEN || IP6H_HOPLIM(&header) != 255 ||
      !ip6_addr_islinklocal(ip6_current_src_addr())) {
    return;
  }

  // The ICMPv6 checksum covers a pseudo-header of the addresses, the length and the next header.
  auto length = IP6H_PLEN(&header);
  if (length < sizeof(ra_header) || IP6_HLEN + length > packet->tot_len) {
    return;
  }
  std::vector<uint8_t> summed(40 + length);
  memcpy(&summed[0], &header.src, 16);
  memcpy(&summed[16], &header.dest, 16);
  summed[34] = static_cast<uint8_t>(length >> 8);
  summed[35] = static_cast<uint8_t>(length);
  summed[39] = IP6_NEXTH_ICMP6;
  pbuf_copy_partial(packet, &summed[40], length, IP6_HLEN);
  if (inet_chksum(summed.data(), static_cast<u16_t>(summed.size()))) {
    return;
  }

  const auto *message = &summed[40];
  if (message[1]) {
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

// IPv6 packets reach a raw socket with their fixed header. An echo reply or a router
// advertisement carries no extension headers, so anything else is neither.
u8_t receivedIcmp6(void *state, raw_pcb *, pbuf *packet, const ip_addr_t *) {
  if (packet->len < IP6_HLEN + 1 ||
      IP6H_NEXTH(static_cast<const ip6_hdr *>(packet->payload)) != IP6_NEXTH_ICMP6) {
    return 0;
  }

  if (static_cast<const uint8_t *>(packet->payload)[IP6_HLEN] == ICMP6_TYPE_RA) {
    receivedAdvertisement(packet);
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

// Every change to any netif advances the configuration's generation. IPv6 addresses are logged here
// as they become usable, since autoconfiguration has no other moment to report them at.
void netifChanged(netif *netif, netif_nsc_reason_t reason, const netif_ext_callback_args_t *args) {
  if ((reason & LWIP_NSC_IPV6_ADDR_STATE_CHANGED) && args) {
    auto slot = args->ipv6_addr_state_changed.addr_index;
    auto before = args->ipv6_addr_state_changed.old_state;
    if (ip6_addr_isvalid(netif_ip6_addr_state(netif, slot)) && !ip6_addr_isvalid(before) &&
        !ip6_addr_isloopback(netif_ip6_addr(netif, slot))) {
      auto *interface = static_cast<const Interface *>(netif->state);
      base::logInfo("%s has %s.", interface ? interface->name().c_str() : "An interface",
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

base::Task Stack::timers() {
  for (;;) {
    netif_poll_all();
    sys_check_timeouts();

    uint64_t sleep = sys_timeouts_sleeptime();
    sleep = sleep == SYS_TIMEOUTS_SLEEPTIME_INFINITE ? kLongestSleep
                                                     : std::min(sleep * 1000, kLongestSleep);
    timer_.setAfter(std::chrono::microseconds(sleep));
    (void)co_await base::Awaitable(executor_, timer_.handle());
  }
}

base::Async<SystemCallError> Stack::echo(const ip_addr_t &destination, uint64_t timeout,
                                         uint64_t &roundTrip) {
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
  auto sent = raw_sendto(version6 ? icmp6_ : icmp_, packet, &destination);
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
