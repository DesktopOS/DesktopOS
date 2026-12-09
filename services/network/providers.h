/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tunnel providers
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include "../loader/failures.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/timer.h>
#include <cstdint>
#include <memory>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <vector>

namespace desktop::network {

// Keeps the installed tunnel providers that system.network's `tunnels` names running: each is
// started through the Open service, started again when it fails, and ended once the settings no
// longer name it. What a provider does with its tunnel is between it and Tunnels. See
// services/network.md#providers.
class Providers {
public:
  explicit Providers(base::Executor &executor);
  Providers(const Providers &) = delete;
  Providers &operator=(const Providers &) = delete;

private:
  struct Provider {
    // Its program's path, as the settings name it.
    std::string path;

    // Whether the settings name it, and whether run() is looking after it.
    bool wanted = false;
    bool running = false;

    // Its process, from when it is started until it has ended, how many it has had, and whether
    // this asked it to end.
    base::Process process;
    uint64_t started = 0;
    bool ending = false;

    // Waits out the delay before it is started again.
    base::Timer delay = base::Timer::create();
  };

  // Follows the settings: starts what they name that is not running, what was given up on
  // included, and ends what they do not.
  void apply();

  // Starts one provider and starts it again as it fails, until it is not wanted, ends on purpose or
  // is given up on.
  base::Task run(std::shared_ptr<Provider> provider);
  base::Async<SystemCallError> start(Provider &provider);

  // Asks a running provider to stop, and ends it if it has not within kGrace.
  base::Task end(std::shared_ptr<Provider> provider);

  base::Executor &executor_;
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> watcher_;
  std::vector<std::shared_ptr<Provider>> providers_;
};

} // namespace desktop::network
