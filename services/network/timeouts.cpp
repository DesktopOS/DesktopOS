/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   lwIP's timeouts
 *   Desktop Network Service
 **********************************************************/
#include "timeouts.h"
#include <algorithm>
#include <chrono>
#include <lwip/dhcp.h>
#include <lwip/igmp.h>
#include <lwip/mld6.h>
#include <lwip/netif.h>
#include <lwip/priv/tcp_priv.h>
#include <lwip/timeouts.h>
#include <vector>

// With timer names, lwIP's header turns sys_timeout into a macro this file cannot define.
static_assert(!LWIP_DEBUG_TIMERNAMES);

namespace desktop::network {
namespace {

// A timeout sys_timeout set.
struct Timeout {
  base::Deadline due;
  sys_timeout_handler handler;
  void *arg;
};

std::vector<Timeout> Timeouts;

// One of lwIP's cyclic timers.
struct Cyclic {
  const lwip_cyclic_timer *timer;

  // Whether lwIP has anything for it to do, or null if it always runs.
  bool (*wanted)();

  // When it next runs, or kForever while it is stopped.
  base::Deadline due;

  std::chrono::milliseconds interval() const {
    return std::chrono::milliseconds(timer->interval_ms);
  }
};

std::vector<Cyclic> Cyclics;

// lwIP's own condition for its TCP timer, which it leaves to tcp_timer_needed and so to a custom
// implementation.
bool tcpWanted() { return tcp_active_pcbs || tcp_tw_pcbs; }

// A group's timer counts down to a delayed report, and mld6_tmr only acts on nonzero ones.
bool mldWanted() {
  netif *netif;
  NETIF_FOREACH(netif) {
    for (auto *group = netif_mld6_data(netif); group; group = group->next) {
      if (group->timer) {
        return true;
      }
    }
  }
  return false;
}

// The same for IPv4's groups.
bool igmpWanted() {
  netif *netif;
  NETIF_FOREACH(netif) {
    for (auto *group = netif_igmp_data(netif); group; group = group->next) {
      if (group->timer) {
        return true;
      }
    }
  }
  return false;
}

// A request's timeout counts down to its retransmission, and dhcp_fine_tmr only acts on nonzero
// ones.
bool dhcpWanted() {
  netif *netif;
  NETIF_FOREACH(netif) {
    auto *dhcp = netif_dhcp_data(netif);
    if (dhcp && dhcp->request_timeout) {
      return true;
    }
  }
  return false;
}

uint64_t TcpTimeouts = 0;

// Runs lwIP's TCP timer and counts the connections whose retransmission timeout it found expired.
// Every second run is a slow tick, which advances tcp_ticks and each running retransmission timer,
// and puts back to zero only the timers that expired in it.
void runTcpTimer() {
  auto ticks = tcp_ticks;
  tcp_tmr();
  if (tcp_ticks == ticks) {
    return;
  }
  for (const auto *pcb = tcp_active_pcbs; pcb; pcb = pcb->next) {
    if ((pcb->flags & TF_RTO) && !pcb->rtime) {
      ++TcpTimeouts;
    }
  }
}

void startCyclicTimers() {
  auto now = base::MonotonicClock::now();
  for (int i = 0; i < lwip_num_cyclic_timers; ++i) {
    const auto &timer = lwip_cyclic_timers[i];
    bool (*wanted)() = nullptr;
    if (timer.handler == tcp_tmr) {
      wanted = tcpWanted;
    } else if (timer.handler == mld6_tmr) {
      wanted = mldWanted;
    } else if (timer.handler == igmp_tmr) {
      wanted = igmpWanted;
    } else if (timer.handler == dhcp_fine_tmr) {
      wanted = dhcpWanted;
    }

    // Those that always run start together, as lwIP starts them, so those with the same interval
    // keep running in the same wake.
    Cyclic cyclic{&timer, wanted, base::kForever};
    if (!wanted) {
      cyclic.due = now + cyclic.interval();
    }
    Cyclics.push_back(cyclic);
  }
}
} // namespace

void runTimeouts(base::Deadline now) {
  // One at a time, finding the earliest afresh each time, since a handler may set or cancel
  // timeouts.
  for (;;) {
    auto timeout = std::min_element(Timeouts.begin(), Timeouts.end(),
                                    [](const auto &a, const auto &b) { return a.due < b.due; });
    auto cyclic = std::min_element(Cyclics.begin(), Cyclics.end(),
                                   [](const auto &a, const auto &b) { return a.due < b.due; });

    if ((timeout != Timeouts.end()) &&
        ((cyclic == Cyclics.end()) || (timeout->due <= cyclic->due))) {
      if (timeout->due > now) {
        return;
      }

      auto run = *timeout;
      Timeouts.erase(timeout);
      run.handler(run.arg);
      continue;
    }

    if ((cyclic == Cyclics.end()) || (cyclic->due > now)) {
      return;
    }

    // On its schedule, unless it fell a whole interval behind, when lwIP starts the interval again
    // from now rather than running it twice.
    auto next = cyclic->due + cyclic->interval();
    cyclic->due = (next <= now) ? now + cyclic->interval() : next;
    if (cyclic->timer->handler == tcp_tmr) {
      runTcpTimer();
    } else {
      cyclic->timer->handler();
    }
  }
}

base::Deadline nextTimeout(base::Deadline now) {
  auto next = base::kForever;
  for (auto &cyclic : Cyclics) {
    if (cyclic.wanted) {
      if (!cyclic.wanted()) {
        cyclic.due = base::kForever;
      } else if (cyclic.due == base::kForever) {
        cyclic.due = now + cyclic.interval();
      }
    }
    next = std::min(next, cyclic.due);
  }

  for (const auto &timeout : Timeouts) {
    next = std::min(next, timeout.due);
  }
  return next;
}

uint64_t tcpTimeouts() { return TcpTimeouts; }
} // namespace desktop::network

extern "C" {
// lwip_init calls this once.
void sys_timeouts_init(void) { desktop::network::startCyclicTimers(); }

void sys_timeout(u32_t msecs, sys_timeout_handler handler, void *arg) {
  desktop::network::Timeouts.push_back(
      {desktop::base::MonotonicClock::now() + std::chrono::milliseconds(msecs), handler, arg});
}

// Cancels the first match, as lwIP does.
void sys_untimeout(sys_timeout_handler handler, void *arg) {
  auto &timeouts = desktop::network::Timeouts;
  auto found = std::find_if(timeouts.begin(), timeouts.end(), [&](const auto &timeout) {
    return (timeout.handler == handler) && (timeout.arg == arg);
  });
  if (found != timeouts.end()) {
    timeouts.erase(found);
  }
}
}
