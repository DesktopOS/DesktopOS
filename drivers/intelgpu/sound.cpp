/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Monitors' sound, for the audio driver
 *   Desktop Drivers
 **********************************************************/
#include "sound.h"

#include <algorithm>
#include <cstdio>
#include <display/edid.h>
#include <utility>

namespace desktop::intel_gpu {
namespace {
// TC1's port, as Linux's enum port counts them: D.
constexpr uint8_t kFirstTypeC = 3;
} // namespace

void Sound::serve(base::Channel client) {
  auto caller = std::make_unique<Caller>(*this);
  caller->server =
      std::make_unique<rpc::DisplayAudio::Server>(executor_, std::move(client), *caller);
  caller->server->onEnded(&Sound::ended, caller.get());
  caller->server->start();
  callers_.push_back(std::move(caller));
}

void Sound::ended(void *caller) {
  auto &gone = *static_cast<Caller *>(caller);
  gone.sound.executor_.spawn(gone.sound.leave(gone));
}

// Any caller that has left with no call still being answered goes, this one or another.
base::Task Sound::leave(Caller &caller) {
  caller.waiting.reset();
  caller.on = caller.wake = false;
  co_await apply();
  std::erase_if(callers_, [](const auto &each) {
    return each->server->finished() && each->server->idle() && !each->on;
  });
}

base::Async<bool> Sound::apply() {
  auto held = co_await lock_.lock();
  auto on = !asleep_ && std::ranges::any_of(callers_, [](const auto &each) { return each->on; });
  auto wake =
      !asleep_ && std::ranges::any_of(callers_, [](const auto &each) { return each->wake; });
  if ((on != powered_) || (wake != woken_)) {
    co_await engine_.powerAudio(on, wake);
    powered_ = on;
    woken_ = wake;
  }
  co_return true;
}

base::rpc::Handled Sound::Caller::power(PowerContext context) {
  if (sound.asleep_ && context.params().getOn()) {
    context.fail(SystemCallError::kNotReady);
    co_return;
  }
  on = context.params().getOn();
  wake = on && context.params().getWake();
  co_await sound.apply();
  if (sound.asleep_ && on) {
    on = wake = false;
    context.fail(SystemCallError::kNotReady);
    co_return;
  }
  context.reply();
}

base::rpc::Handled Sound::Caller::monitors(MonitorsContext context) {
  if (context.params().getSince() != sound.generation_) {
    sound.describe(context);
  } else if (waiting) {
    context.fail(SystemCallError::kNotReady);
  } else {
    waiting.emplace(std::move(context));
  }
  co_return;
}

void Sound::describe(Caller::MonitorsContext &context) const {
  context.results().setGeneration(generation_);
  auto count = std::ranges::count_if(told_, [](const auto &each) { return each.has_value(); });
  auto monitors = context.results().initMonitors(static_cast<unsigned>(count));
  unsigned at = 0;
  for (const auto &each : told_) {
    if (each) {
      auto into = monitors[at++];
      into.setPort(each->port);
      into.setName(each->name.c_str());
      into.setModel(each->model.c_str());
      into.setLit(each->lit);
    }
  }
  context.reply();
}

void Sound::publish() {
  if (held_ || (told_ == monitors_)) {
    return;
  }
  told_ = monitors_;
  // Zero reads now, so the generation never takes it.
  if (!++generation_) {
    ++generation_;
  }
  for (auto &caller : callers_) {
    if (auto waiting = std::exchange(caller->waiting, {})) {
      describe(*waiting);
    }
  }
}

void Sound::lit(unsigned index) {
  auto &monitor = engine_.monitor(index);
  auto edid = monitor.found() ? display::parseEdid(monitor.found()->edid) : std::nullopt;
  if (!edid) {
    return;
  }
  char model[16];
  snprintf(model, sizeof(model), "%s-%04X", edid->manufacturer.c_str(), edid->product);
  monitors_[index] = Monitor{.port = static_cast<uint8_t>(kFirstTypeC + index),
                             .name = edid->name.empty() ? monitor.name() : edid->name,
                             .model = model,
                             .lit = ++lightings_[index]};
  publish();
}

void Sound::dark(unsigned index) {
  monitors_[index].reset();
  publish();
}

base::Async<bool> Sound::suspend() {
  asleep_ = true;
  co_return co_await apply();
}

base::Async<bool> Sound::resume() {
  asleep_ = false;
  co_return co_await apply();
}

void Sound::settle() {
  held_ = false;
  publish();
}
} // namespace desktop::intel_gpu
