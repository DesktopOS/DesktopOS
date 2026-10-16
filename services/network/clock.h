/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Setting the clock from time servers
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include "stack.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/system/systemcall.h>
#include <base/timer.h>
#include <cstdint>
#include <lwip/ip_addr.h>
#include <string>
#include <vector>

namespace desktop::network {
class Resolver;

// A time server as the settings name it: a host name or an address, and the port it answers on.
struct TimeServer {
  std::string text;
  std::string host;
  uint16_t port = 123;
};

// Parses "pool.ntp.org", "pool.ntp.org:1123", "192.0.2.1", "192.0.2.1:1123", "2001:db8::1" or
// "[2001:db8::1]:1123". False if it is none of those.
bool parseTimeServer(const std::string &text, TimeServer &server);

// Sets the real-time clock from SNTP servers (RFC 4330): when the network first comes up, then
// hourly, and whenever someone asks. Runs on the stack's executor. See
// services/network.md#the-clock.
class Clock {
public:
  Clock(Stack &stack, Resolver &resolver);
  Clock(const Clock &) = delete;
  Clock &operator=(const Clock &) = delete;

  // The last exchange that set the clock.
  struct Sample {
    TimeServer server;
    ip_addr_t address{};
    uint8_t stratum = 0;
    // How far the clock was behind the server's, in microseconds; negative when it was ahead.
    int64_t offset = 0;
    // The round trip less the time the server held the request.
    int64_t delay = 0;
    // When, in microseconds since the epoch on the corrected clock.
    uint64_t when = 0;
  };

  // From the settings: whether to synchronize, and the servers to ask in order. Asks them at once
  // if they changed.
  void configure(bool enabled, std::vector<TimeServer> servers);

  // Called when the network configuration changes, so a clock not yet set is set once it can be.
  void networkChanged();

  bool enabled() const { return enabled_; }
  const std::vector<TimeServer> &servers() const { return servers_; }

  // Whether the clock has been set since the service started, and from what.
  bool synchronized() const { return synchronized_; }
  const Sample &last() const { return last_; }

  // Starts a round of asking the servers in order once any round already asking has finished, and
  // waits for it. kNotReady when synchronization is off or there are no servers, and kAccessDenied
  // when the service may not set the clock. Otherwise a round that sets nothing fails as its last
  // attempt did: kNotFound for a name that did not resolve or an address with no route, kTimedOut
  // for a server that did not answer, kUnexpected for one whose answer was unusable.
  base::Async<SystemCallError> synchronize();

  base::Task run();

private:
  base::Async<SystemCallError> round();
  base::Async<SystemCallError> ask(const TimeServer &server, const ip_addr_t &address);
  void wake();

  Stack &stack_;
  Resolver &resolver_;
  base::Timer timer_ = base::Timer::create();
  base::Waiters finished_;

  bool configured_ = false;
  bool enabled_ = true;
  std::vector<TimeServer> servers_;

  // Rounds asked for and rounds finished; a round started after a request satisfies it.
  uint64_t requested_ = 0;
  uint64_t completed_ = 0;
  SystemCallError result_ = SystemCallError::kNotReady;

  // On the monotonic clock, in microseconds: when the last round started, and when the next is due.
  uint64_t attempted_ = 0;
  uint64_t due_ = 0;

  bool synchronized_ = false;
  bool reported_ = false;
  Sample last_;
};
} // namespace desktop::network
