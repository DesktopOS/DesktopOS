/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Listening for a saved guest's servers
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/system/handle.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace desktop::machines::service {

// While the guest is saved, the service listens where Linux's servers did: at each port, on the
// host's 127.0.0.1 and ::1. The first connection has the guest resumed. Every listener closes then,
// so that the monitor can listen there again, and each connection taken is relayed to the monitor
// on a session of its own. See services/machines.md#servers-in-linux.
class SavedServers {
public:
  // A session for a connection to `port`, made over IPv6 or IPv4, which starts the guest if it is
  // not running; or why there is none.
  using Open = std::function<base::Async<std::pair<SystemCallError, base::Channel>>(uint32_t port,
                                                                                    bool ipv6)>;

  SavedServers(base::Executor &executor, Open open);
  ~SavedServers();

  // Listens at `ports`, in place of where it listened, logging each it cannot.
  void listen(const std::vector<uint32_t> &ports);

  // Stops listening.
  void close();

private:
  struct Listener {
    uint32_t port = 0;
    bool ipv6 = false;
    int socket = -1;
    EventHandle readiness;
  };

  base::Task watch(uint64_t generation);
  void accepted(int socket, uint32_t port, bool ipv6);
  base::Task relay(int socket, EventHandle readiness, uint32_t port, bool ipv6);

  base::Executor &executor_;
  Open open_;
  std::vector<Listener> listeners_;
  // Changed as the listeners are replaced or closed, which ends the watch of the ones before.
  uint64_t generation_ = 0;
};
} // namespace desktop::machines::service
