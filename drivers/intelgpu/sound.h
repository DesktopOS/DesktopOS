/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Monitors' sound, for the audio driver
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "engine.h"

#include <array>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/server.h>
#include <cstdint>
#include <displayaudio.capnp.h>
#include <displayaudio.rpc.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace desktop::intel_gpu {

// The "display-audio" class (drivers/displayaudio.capnp): the codec's power for as long as a caller
// asks for it, and the lit monitors that take sound. See
// drivers/intelgpu/README.md#a-monitors-sound.
class Sound {
public:
  Sound(base::Executor &executor, Engine &engine)
      : executor_(executor), engine_(engine), lock_(executor) {}

  void serve(base::Channel client);

  // The monitor on that Type-C port was lit, or is about to go dark.
  void lit(unsigned index);
  void dark(unsigned index);

  // Around a suspend to idle: from `hold` until `settle` callers see the monitors as they were, so
  // that one lit again on waking was never gone; and between `suspend` and `resume` the codec has
  // no power, which callers get back as they had it. Always true.
  void hold() { held_ = true; }
  base::Async<bool> suspend();
  base::Async<bool> resume();
  void settle();

private:
  struct Monitor {
    uint8_t port = 0;
    std::string name;
    std::string model;
    uint32_t lit = 0;
    bool operator==(const Monitor &) const = default;
  };
  using Monitors = std::array<std::optional<Monitor>, Engine::kMonitors>;

  // A connection, and what it asks for.
  struct Caller final : rpc::DisplayAudio::Service {
    explicit Caller(Sound &sound) : sound(sound) {}

    base::rpc::Handled power(PowerContext context) override;
    base::rpc::Handled monitors(MonitorsContext context) override;

    Sound &sound;
    std::unique_ptr<rpc::DisplayAudio::Server> server;
    std::optional<MonitorsContext> waiting;
    bool on = false;
    bool wake = false;
  };

  static void ended(void *caller);
  base::Task leave(Caller &caller);
  // The codec powered as the callers together ask. Always true.
  base::Async<bool> apply();
  void publish();
  void describe(Caller::MonitorsContext &context) const;

  base::Executor &executor_;
  Engine &engine_;
  // One change of the codec's power at a time.
  base::AsyncMutex lock_;
  std::vector<std::unique_ptr<Caller>> callers_;
  // The codec's power now, and whether it is woken.
  bool powered_ = false;
  bool woken_ = false;
  bool asleep_ = false;
  // The monitors as they are, and as callers were told of them, which holding keeps.
  Monitors monitors_;
  Monitors told_;
  bool held_ = false;
  uint32_t generation_ = 1;
  std::array<uint32_t, Engine::kMonitors> lightings_{};
};
} // namespace desktop::intel_gpu
