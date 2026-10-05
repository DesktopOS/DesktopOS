/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Setting the clock from time servers
 *   Desktop Network Service
 **********************************************************/
#include "clock.h"

#include "resolver.h"

#include <algorithm>
#include <array>
#include <base/log.h>
#include <base/process.h>
#include <base/system/time.h>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/udp.h>
#include <memory>

namespace desktop::network {
namespace {
constexpr size_t kPacketSize = 48;

// Seconds from NTP's epoch, 1900, to the Unix epoch.
constexpr int64_t kNtpToUnix = 2'208'988'800;

// How long one server address is given to answer, and how many of a name's addresses are asked.
constexpr uint64_t kAttemptMicroseconds = 2'000'000;
constexpr size_t kAddressesPerServer = 4;

// After setting the clock, the next round is due this much later. A failed round is retried after
// the first delay, doubling up to the interval.
constexpr uint64_t kIntervalMicroseconds = 3'600'000'000;
constexpr uint64_t kFirstRetryMicroseconds = 64'000'000;

// Automatic rounds start at least this far apart, however often the network changes.
constexpr uint64_t kSpacingMicroseconds = 5'000'000;

// Offsets smaller than this are recorded but not applied: they are within what the exchange's own
// asymmetry can explain.
constexpr int64_t kStepMicroseconds = 1000;

uint64_t microseconds() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return uint64_t(now.tv_sec) * 1'000'000 + uint64_t(now.tv_nsec) / 1000;
}

int64_t realtime() {
  timespec now{};
  clock_gettime(CLOCK_REALTIME, &now);
  return int64_t(now.tv_sec) * 1'000'000 + now.tv_nsec / 1000;
}

uint64_t get64(const uint8_t *at) {
  uint64_t value = 0;
  for (unsigned index = 0; index < 8; ++index) {
    value = (value << 8) | at[index];
  }
  return value;
}

// An NTP timestamp as microseconds since the Unix epoch. A timestamp with its top bit clear is
// taken to be in the era after 2036, which keeps this right until 2104.
int64_t unixMicroseconds(uint64_t timestamp) {
  auto seconds = int64_t(timestamp >> 32);
  if (!(seconds & 0x8000'0000)) {
    seconds += int64_t{1} << 32;
  }
  auto fraction = int64_t(((timestamp & 0xffff'ffff) * 1'000'000) >> 32);
  return (seconds - kNtpToUnix) * 1'000'000 + fraction;
}

// Whether off-link traffic has somewhere to go: the default interface has an IPv4 address, or a
// preferred IPv6 address beyond its link.
bool reachable() {
  auto *netif = netif_default;
  if (!netif || !netif_is_up(netif) || !netif_is_link_up(netif)) {
    return false;
  }
  if (!ip4_addr_isany_val(*netif_ip4_addr(netif))) {
    return true;
  }
  for (int slot = 0; slot < LWIP_IPV6_NUM_ADDRESSES; ++slot) {
    if (ip6_addr_ispreferred(netif_ip6_addr_state(netif, slot)) &&
        !ip6_addr_islinklocal(netif_ip6_addr(netif, slot))) {
      return true;
    }
  }
  return false;
}

// One request sent to one server address. The receive callback keeps the first reply that echoes
// the request's transmit timestamp, notes when it came, and fires the timer early.
struct Exchange {
  base::Timer timer = base::Timer::create();
  udp_pcb *pcb = nullptr;
  ip_addr_t address{};
  uint16_t port = 0;
  uint8_t nonce[8] = {};
  std::array<uint8_t, kPacketSize> reply{};
  uint64_t arrived = 0;
  bool answered = false;

  ~Exchange() {
    if (pcb) {
      udp_remove(pcb);
    }
  }
};

void received(void *state, udp_pcb *, pbuf *packet, const ip_addr_t *source, u16_t port) {
  auto arrived = microseconds();
  auto &exchange = *static_cast<Exchange *>(state);
  if (!exchange.answered && port == exchange.port && ip_addr_eq(source, &exchange.address) &&
      packet->tot_len >= kPacketSize) {
    std::array<uint8_t, kPacketSize> reply;
    pbuf_copy_partial(packet, reply.data(), kPacketSize, 0);
    // The originate timestamp is the transmit timestamp the request carried, which was random.
    if (!memcmp(reply.data() + 24, exchange.nonce, sizeof(exchange.nonce))) {
      exchange.reply = reply;
      exchange.arrived = arrived;
      exchange.answered = true;
      exchange.timer.set(kSystemCallTimerRelative, 0);
    }
  }
  pbuf_free(packet);
}
} // namespace

bool parseTimeServer(const std::string &text, TimeServer &server) {
  std::string host = text;
  std::string port;
  if (!text.empty() && text.front() == '[') {
    auto close = text.find(']');
    if (close == std::string::npos || (close + 1 != text.size() && text[close + 1] != ':')) {
      return false;
    }
    host = text.substr(1, close - 1);
    port = close + 1 == text.size() ? "" : text.substr(close + 2);
    if (close + 1 != text.size() && port.empty()) {
      return false;
    }
  } else if (std::count(text.begin(), text.end(), ':') == 1) {
    auto colon = text.find(':');
    host = text.substr(0, colon);
    port = text.substr(colon + 1);
    if (port.empty()) {
      return false;
    }
  }

  ip_addr_t address;
  auto literal = ipaddr_aton(host.c_str(), &address);
  if (host.empty() || (literal && ip_addr_isany_val(address)) ||
      std::any_of(host.begin(), host.end(),
                  [](char character) { return static_cast<unsigned char>(character) <= ' '; })) {
    return false;
  }

  // A link-local server needs an interface to be reached through, which this form cannot name.
  if (literal && IP_IS_V6_VAL(address) && ip6_addr_has_scope(ip_2_ip6(&address), IP6_UNKNOWN)) {
    return false;
  }

  TimeServer parsed;
  parsed.text = text;
  parsed.host = host;
  if (!port.empty()) {
    char *end = nullptr;
    auto number = strtoul(port.c_str(), &end, 10);
    if (*end || !number || number > 65535) {
      return false;
    }
    parsed.port = static_cast<uint16_t>(number);
  }

  server = std::move(parsed);
  return true;
}

Clock::Clock(Stack &stack, Resolver &resolver)
    : stack_(stack), resolver_(resolver), finished_(stack.executor()) {}

void Clock::configure(bool enabled, std::vector<TimeServer> servers) {
  auto same = enabled == enabled_ && servers.size() == servers_.size() &&
              std::equal(servers.begin(), servers.end(), servers_.begin(),
                         [](const auto &one, const auto &other) { return one.text == other.text; });
  if (same) {
    return;
  }

  enabled_ = enabled;
  servers_ = std::move(servers);

  // New servers are asked at once, as if someone had asked; the first configuration only sets
  // what the first automatic round will ask.
  if (configured_ && enabled_) {
    ++requested_;
  }
  configured_ = true;
  wake();
}

void Clock::networkChanged() {
  if (!synchronized_ && enabled_) {
    due_ = std::min(due_, attempted_ + kSpacingMicroseconds);
    wake();
  }
}

void Clock::wake() { timer_.set(kSystemCallTimerRelative, 0); }

base::Async<SystemCallError> Clock::synchronize() {
  auto ticket = ++requested_;
  wake();
  while (completed_ < ticket) {
    co_await finished_;
  }
  co_return result_;
}

base::Task Clock::run() {
  uint64_t retry = kFirstRetryMicroseconds;
  for (;;) {
    auto now = microseconds();
    auto asked = requested_ > completed_;
    auto automatic = enabled_ && !servers_.empty() && now >= due_ && reachable();
    if (asked || automatic) {
      auto covers = requested_;
      attempted_ = now;
      base::logDebug("Asking the time servers%s.", asked ? " as requested" : "");
      auto status = co_await round();
      result_ = status;
      completed_ = covers;
      finished_.notify();

      if (status == SystemCallError::kSuccess) {
        retry = kFirstRetryMicroseconds;
        due_ = microseconds() + kIntervalMicroseconds;
      } else {
        due_ = microseconds() + retry;
        retry = std::min(retry * 2, kIntervalMicroseconds);
      }
      continue;
    }

    // Nothing to do until the next round is due, or, with no way to reach a server, until the
    // network or the settings change, which wake this early.
    auto wait = kIntervalMicroseconds;
    if (enabled_ && !servers_.empty() && reachable()) {
      wait = due_ - now;
    }
    timer_.set(kSystemCallTimerRelative, wait);
    (void)co_await base::Awaitable(stack_.executor(), timer_.handle());
  }
}

base::Async<SystemCallError> Clock::round() {
  if (!enabled_ || servers_.empty()) {
    co_return SystemCallError::kNotReady;
  }

  // A copy: the settings can change while this waits.
  auto servers = servers_;
  auto failure = SystemCallError::kNotFound;
  for (const auto &server : servers) {
    std::vector<ip_addr_t> addresses;
    ip_addr_t literal;
    if (ipaddr_aton(server.host.c_str(), &literal)) {
      addresses.push_back(literal);
    } else {
      Resolver::Found found;
      auto status = co_await resolver_.resolve(server.host, true, true, found);
      if (status != SystemCallError::kSuccess) {
        base::logDebug("Time server %s could not be resolved (%ld).", server.text.c_str(),
                       static_cast<long>(status));
        failure = SystemCallError::kNotFound;
        continue;
      }
      addresses = std::move(found.addresses);
    }

    for (size_t index = 0; index < addresses.size() && index < kAddressesPerServer; ++index) {
      auto status = co_await ask(server, addresses[index]);
      if (status == SystemCallError::kSuccess || status == SystemCallError::kAccess) {
        co_return status;
      }
      failure = status;
    }
  }

  if (!reported_) {
    reported_ = true;
    base::logInfo("The clock was not set from a time server (%ld); it keeps its own time.",
                  static_cast<long>(failure));
  }
  co_return failure;
}

base::Async<SystemCallError> Clock::ask(const TimeServer &server, const ip_addr_t &address) {
  auto sent = std::make_shared<Exchange>();
  sent->address = address;
  sent->port = server.port;
  for (unsigned index = 0; index < sizeof(sent->nonce); index += 4) {
    auto value = desktopLwipRandom();
    memcpy(sent->nonce + index, &value, 4);
  }

  sent->pcb = udp_new_ip_type(IP_GET_TYPE(&address));
  if (!sent->pcb) {
    co_return SystemCallError::kNoMemory;
  }
  auto any = IP_IS_V6_VAL(address) ? IP6_ADDR_ANY : IP4_ADDR_ANY;
  if (udp_bind(sent->pcb, any, 0) != ERR_OK) {
    co_return SystemCallError::kNoMemory;
  }
  udp_recv(sent->pcb, received, sent.get());

  // Version 4, client mode, and nothing else but the transmit timestamp, which the server echoes
  // as the reply's originate timestamp. It is random rather than the time, as RFC 9109 suggests,
  // so a forged reply has to guess it; the time it stands for is kept here.
  uint8_t request[kPacketSize] = {};
  request[0] = (4 << 3) | 3;
  memcpy(request + 40, sent->nonce, sizeof(sent->nonce));
  auto packet = pbuf_alloc(PBUF_TRANSPORT, kPacketSize, PBUF_RAM);
  if (!packet) {
    co_return SystemCallError::kNoMemory;
  }
  pbuf_take(packet, request, kPacketSize);

  auto sentAt = realtime();
  auto sentTicks = microseconds();
  auto error = udp_sendto(sent->pcb, packet, &address, server.port);
  pbuf_free(packet);
  stack_.poke();
  if (error != ERR_OK) {
    co_return SystemCallError::kNotFound;
  }

  sent->timer.set(kSystemCallTimerRelative, kAttemptMicroseconds);
  (void)co_await base::Awaitable(stack_.executor(), sent->timer.handle());
  udp_remove(std::exchange(sent->pcb, nullptr));
  if (!sent->answered) {
    co_return SystemCallError::kTimedOut;
  }

  // Leap indicator 3 is a server that is not synchronized itself; stratum 0 is a refusal (a "kiss
  // of death"), and past 15 is unsynchronized.
  const auto &reply = sent->reply;
  auto leap = reply[0] >> 6;
  auto version = (reply[0] >> 3) & 7;
  auto mode = reply[0] & 7;
  auto stratum = reply[1];
  auto receive = get64(reply.data() + 32);
  auto transmit = get64(reply.data() + 40);
  if (mode != 4 || version < 3 || version > 4 || leap == 3 || !stratum || stratum > 15 ||
      !receive || !transmit) {
    base::logDebug("Time server %s sent an unusable reply.", server.text.c_str());
    co_return SystemCallError::kUnexpected;
  }

  // The four timestamps of RFC 4330 section 5, on the real-time clock. The arrival is measured on
  // the monotonic clock, so nothing setting the real-time one in between can distort it.
  auto t1 = sentAt;
  auto t2 = unixMicroseconds(receive);
  auto t3 = unixMicroseconds(transmit);
  auto t4 = sentAt + int64_t(sent->arrived - sentTicks);
  auto offset = ((t2 - t1) + (t3 - t4)) / 2;
  auto delay = std::max<int64_t>((t4 - t1) - (t3 - t2), 0);

  if (std::abs(offset) >= kStepMicroseconds) {
    auto target = realtime() + offset;
    auto system = base::systemHandle();
    auto status = target < 0 ? SystemCallError::kInvalid
                             : base::clockSet(system, uint64_t(target) / 1'000'000,
                                              uint64_t(target) % 1'000'000 * 1000);
    if (status != SystemCallError::kSuccess) {
      base::logWarning("The clock could not be set (%ld).", static_cast<long>(status));
      co_return (status == SystemCallError::kBadFile) ? SystemCallError::kAccess : status;
    }
  }

  auto first = !synchronized_;
  synchronized_ = true;
  reported_ = false;
  last_ = {server, address, stratum, offset, delay, uint64_t(realtime())};
  if (first || std::abs(offset) >= 1'000'000) {
    base::logInfo("The clock was set from %s, %lld ms %s.", server.text.c_str(),
                  static_cast<long long>(std::abs(offset) / 1000),
                  offset >= 0 ? "forward" : "back");
  }
  co_return SystemCallError::kSuccess;
}
} // namespace desktop::network
