/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The TCP/IP stack
 *   Desktop Network Service
 **********************************************************/
#include "stack.h"

#include <base/log.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <lwip/def.h>
#include <lwip/inet_chksum.h>
#include <lwip/init.h>
#include <lwip/ip4.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/prot/icmp.h>
#include <lwip/prot/ip4.h>
#include <lwip/raw.h>
#include <lwip/timeouts.h>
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
// ICMP handling, which answers requests.
u8_t receivedIcmp(void *state, raw_pcb *, pbuf *packet, const ip_addr_t *) {
  auto &stack = *static_cast<Stack *>(state);
  if (packet->tot_len < IP_HLEN) {
    return 0;
  }

  auto header = static_cast<const ip_hdr *>(packet->payload);
  auto headerLength = IPH_HL_BYTES(header);
  icmp_echo_hdr echo;
  if (pbuf_copy_partial(packet, &echo, sizeof(echo), headerLength) != sizeof(echo) ||
      echo.type != ICMP_ER) {
    return 0;
  }

  if (!stack.answer(lwip_ntohs(echo.id), lwip_ntohs(echo.seqno))) {
    return 0;
  }

  pbuf_free(packet);
  return 1;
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
  timer.set(kSystemCallTimerRelative, timeout);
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

Stack::Stack(base::Executor &executor)
    : executor_(executor), timer_(base::Timer::create()), changes_(executor) {
  lwip_init();

  icmp_ = raw_new(IP_PROTO_ICMP);
  if (!icmp_) {
    throw std::bad_alloc();
  }
  raw_recv(icmp_, receivedIcmp, this);
  echoIdentifier_ = static_cast<uint16_t>(desktopLwipRandom());

  executor_.spawn(timers());
}

void Stack::poke() { timer_.set(kSystemCallTimerRelative, 0); }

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
    if (candidate->flags & NETIF_FLAG_ETHARP) {
      if (!ip4_addr_isany_val(*netif_ip4_addr(candidate)) && netif_is_link_up(candidate)) {
        if (!ip4_addr_isany_val(*netif_ip4_gw(candidate))) {
          chosen = candidate;
          break;
        }
        if (!chosen) {
          chosen = candidate;
        }
      }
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
    timer_.set(kSystemCallTimerRelative, sleep);
    (void)co_await base::Awaitable(executor_, timer_.handle());
  }
}

base::Async<SystemCallError> Stack::echo(const ip4_addr_t &destination, uint64_t timeout,
                                         uint64_t &roundTrip) {
  auto packet = pbuf_alloc(PBUF_IP, sizeof(icmp_echo_hdr) + kEchoPayload, PBUF_RAM);
  if (!packet) {
    co_return SystemCallError::kNoMemory;
  }

  auto record = std::make_shared<Echo>();
  record->sequence = ++echoSequence_;

  auto header = static_cast<icmp_echo_hdr *>(packet->payload);
  header->type = ICMP_ECHO;
  header->code = 0;
  header->chksum = 0;
  header->id = lwip_htons(echoIdentifier_);
  header->seqno = lwip_htons(record->sequence);
  auto payload = reinterpret_cast<uint8_t *>(header + 1);
  for (size_t index = 0; index < kEchoPayload; ++index) {
    payload[index] = static_cast<uint8_t>(index);
  }
  header->chksum = inet_chksum(header, packet->len);

  ip_addr_t to;
  ip_addr_copy_from_ip4(to, destination);
  record->sent = microseconds();
  auto sent = raw_sendto(icmp_, packet, &to);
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
