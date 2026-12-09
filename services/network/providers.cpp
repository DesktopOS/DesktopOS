/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tunnel providers
 *   Desktop Network Service
 **********************************************************/
#include "providers.h"

#include <algorithm>
#include <base/channel.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/attention.h>
#include <chrono>
#include <open.rpc.h>
#include <utility>

namespace desktop::network {
namespace {
using State = ::Network::ProviderState;

// How long a provider that is turned off has to end, so that it can take leave of its network.
constexpr auto kGrace = std::chrono::seconds(5);

std::chrono::nanoseconds now() { return std::chrono::steady_clock::now().time_since_epoch(); }
} // namespace

Providers::Providers(Stack &stack) : stack_(stack), executor_(stack.executor()) {
  settings::Diagnostic error;
  settings_ = settings::domain::open({}, "system.network", error);
  if (!settings_) {
    // Interfaces reads the same settings and has said why they could not be read.
    return;
  }
  settings_->subscribe("tunnels", [this](std::string_view, const settings::Value *,
                                         const settings::Value *) { apply(); });
  watcher_ =
      std::make_unique<settings::Watcher>(executor_, *settings_, settings::Roots{},
                                          "system.network", [](const settings::Diagnostic &) {});
  apply();
}

std::vector<Providers::Status> Providers::all() const {
  std::vector<Status> named;
  for (const auto &provider : providers_) {
    if (provider->wanted) {
      named.push_back({provider->path, provider->state});
    }
  }
  return named;
}

void Providers::note(Provider &provider, State state) {
  if (std::exchange(provider.state, state) != state) {
    stack_.changed();
  }
}

void Providers::apply() {
  std::vector<std::string> named;
  if (const auto *value = settings_->get("tunnels"); value && value->isArray()) {
    for (const auto &path : value->asArray()) {
      if (path.isString() && !std::ranges::contains(named, path.asString())) {
        named.push_back(path.asString());
      }
    }
  }

  for (auto &provider : providers_) {
    auto wanted = std::ranges::contains(named, provider->path);
    if (provider->wanted && !wanted) {
      base::logInfo("%s was turned off.", provider->path.c_str());
      provider->delay.setAfter(std::chrono::nanoseconds(0));
      if (provider->process.valid() && !provider->ending) {
        executor_.spawn(end(provider));
      }
    }
    provider->wanted = wanted;
  }
  std::erase_if(providers_,
                [](const auto &provider) { return !provider->wanted && !provider->running; });

  for (const auto &path : named) {
    auto found = std::ranges::find(providers_, path, &Provider::path);
    if (found == providers_.end()) {
      auto provider = std::make_shared<Provider>();
      provider->path = path;
      provider->wanted = true;
      found = providers_.insert(providers_.end(), std::move(provider));
    }
    if (!(*found)->running) {
      (*found)->running = true;
      (*found)->state = State::STARTING;
      executor_.spawn(run(*found));
    }
  }
  stack_.changed();
}

base::Task Providers::run(std::shared_ptr<Provider> provider) {
  const auto *path = provider->path.c_str();
  loader::Failures failures;
  while (provider->wanted) {
    note(*provider, State::STARTING);
    auto status = co_await start(*provider);
    if (status == SystemCallError::kSuccess) {
      note(*provider, State::RUNNING);
      base::logInfo("%s was started, to provide tunnels.", path);
      if (!provider->wanted) {
        executor_.spawn(end(provider));
      }
      (void)co_await base::Awaitable(executor_, provider->process.handle());
      long code = 0;
      (void)provider->process.tryExitCode(&code);
      provider->process = base::Process();

      // Turned off, and perhaps on again since, which starts it afresh.
      if (std::exchange(provider->ending, false)) {
        failures = {};
        continue;
      }
      if (!code) {
        base::logInfo("%s has ended. It is started again when the network settings change or the "
                      "machine starts.",
                      path);
        note(*provider, State::ENDED);
        break;
      }
      note(*provider, State::STARTING);
      base::logWarning("%s ended with %#lx.", path, code);
    } else if (status == SystemCallError::kNotReady) {
      // The machine is stopping.
      break;
    } else if ((status == SystemCallError::kCanceled) ||
               (status == SystemCallError::kAccessDenied) ||
               (status == SystemCallError::kNotFound)) {
      base::logWarning(
          "%s was not started: %s.", path,
          (status == SystemCallError::kNotFound)   ? "no tunnel provider is installed there"
          : (status == SystemCallError::kCanceled) ? "it was declined on its review sheet"
                                                   : "its use of network:tunnel was not approved");
      note(*provider, (status == SystemCallError::kNotFound) ? State::MISSING : State::DECLINED);
      break;
    } else {
      base::logWarning("%s could not be started (%ld).", path, static_cast<long>(status));
    }

    if (!failures.record(now())) {
      base::logError("%s has failed too often and is not started again until the network settings "
                     "change or the machine starts.",
                     path);
      note(*provider, State::FAILED);
      break;
    }
    provider->delay.setAfter(failures.delay());
    if (provider->wanted) {
      (void)co_await base::Awaitable(executor_, provider->delay.handle());
    }
  }
  provider->running = false;
  if (!provider->wanted) {
    std::erase(providers_, provider);
  }
}

base::Async<SystemCallError> Providers::start(Provider &provider) {
  auto opened = co_await base::openService(executor_, "open");
  if (!opened.ok()) {
    co_return opened.status();
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client open(transport);
  transport.start();
  auto request = open.tunnelRequest();
  request.setPath(provider.path.c_str());
  // Answered once a person has, when its review sheet is shown.
  auto started = co_await request.send();
  transport.stop();
  if (started.ok()) {
    provider.process = started.handles.process.take();
    ++provider.started;
  }
  co_return started.status();
}

base::Task Providers::end(std::shared_ptr<Provider> provider) {
  provider->ending = true;
  if (base::attentionPost(provider->process.handle(), kSignalTerminate) !=
      SystemCallError::kSuccess) {
    co_return;
  }
  auto asked = provider->started;
  auto timer = base::Timer::create();
  timer.setAfter(kGrace);
  (void)co_await base::Awaitable(executor_, timer.handle());

  if (provider->process.valid() && (provider->started == asked)) {
    base::logWarning("%s did not stop when asked; it is ended.", provider->path.c_str());
    (void)base::processTerminate(provider->process.handle(), signalledExitCode(kSignalNumberKill));
  }
}

} // namespace desktop::network
