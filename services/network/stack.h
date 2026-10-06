/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The TCP/IP stack
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/timer.h>
#include <coroutine>
#include <cstdint>
#include <memory>
#include <vector>

struct raw_pcb;
struct pbuf;
struct netif;
struct ip_addr;
typedef struct ip_addr ip_addr_t;

namespace desktop::network {

// Coroutines waiting for one kind of change. Woken all at once; each rechecks its condition.
class Waiters {
public:
  explicit Waiters(base::Executor &executor) : executor_(executor) {}
  bool await_ready() const noexcept { return false; }
  void await_suspend(std::coroutine_handle<> waiter) { waiting_.push_back(waiter); }
  void await_resume() const noexcept {}
  void notify() {
    // Taken first: ready() may resume inline and register another wait.
    auto pending = std::exchange(waiting_, {});
    for (auto waiter : pending) {
      executor_.ready(waiter);
    }
  }

private:
  base::Executor &executor_;
  std::vector<std::coroutine_handle<>> waiting_;
};

// lwIP and what drives it. lwIP has no thread of its own and no locking: every call into it happens
// on this executor's thread, and its timers run when `poke` or their own deadline wakes the timer
// task.
class Stack {
public:
  explicit Stack(base::Executor &executor);
  Stack(const Stack &) = delete;
  Stack &operator=(const Stack &) = delete;

  base::Executor &executor() { return executor_; }

  // Runs lwIP's timers and loopback delivery as soon as the executor next turns. Called after
  // anything that may have queued loopback traffic or added a timeout sooner than the one the timer
  // task is sleeping towards.
  void poke();

  // The configuration as Network.configuration reports it: generations start at 1 and every change
  // to an interface, address, route or DNS server advances it.
  uint64_t generation() const { return generation_; }
  void changed();
  Waiters &changes() { return changes_; }

  // Chooses the interface off-link IPv4 traffic leaves through, among those whose link is up and
  // that have an address: one with a gateway before one without, then wired before wireless, then
  // the first. Called whenever an interface's addresses or link change. IPv6 is chosen per packet,
  // by ipv6Default (interface.h).
  void chooseDefault();

  struct Echo;

  // Sends an ICMP or ICMPv6 echo request and waits up to `timeout` microseconds for its reply.
  // kNotFound when no interface reaches the destination.
  base::Async<SystemCallError> echo(const ip_addr_t &destination, uint64_t timeout,
                                    uint64_t &roundTrip);

  // Called by the receive callbacks with an echo reply's identifier and sequence. True if it
  // answered an outstanding echo.
  bool answer(uint16_t identifier, uint16_t sequence);

private:
  base::Task timers();

  base::Executor &executor_;
  base::Timer timer_;
  Waiters changes_;
  uint64_t generation_ = 1;

  raw_pcb *icmp_ = nullptr;
  raw_pcb *icmp6_ = nullptr;
  uint16_t echoIdentifier_ = 0;
  uint16_t echoSequence_ = 0;
  std::vector<std::shared_ptr<Echo>> echoes_;
};
} // namespace desktop::network
