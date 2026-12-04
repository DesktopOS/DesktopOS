/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a GPU's rings did, for Gpu.powerSample
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <array>
#include <chrono>
#include <cstdint>
#include <gpu.rpc.h>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace desktop::gpuservice {

// What one ring has done since its driver started, as Gpu.powerSample reports it (GpuRingSample in
// drivers/gpu.capnp): the stretches it sat empty, by the program whose work ran last and the one
// whose submission ended the stretch, and how long each program's work held it. A program is named
// as BackendContext::owner names it: the application, or empty for the driver's own work. The
// driver says when the ring goes from empty to holding work and back, and how long work held it,
// measured as well as its hardware lets it.
class RingUse {
public:
  using Clock = std::chrono::steady_clock;

  // How many stretches the ring sat empty, in total and by length: under 0.1, 0.5, 1, 2, 5, 10 and
  // 20 ms, and longer.
  static constexpr size_t kIdleLengths = 8;
  struct IdleTimes {
    uint64_t count = 0;
    uint64_t microseconds = 0;
    std::array<uint64_t, kIdleLengths> lengths{};
  };
  // How many submissions a program made and how long they held the ring.
  struct WorkTimes {
    uint64_t submissions = 0;
    uint64_t microseconds = 0;
  };
  using Idle = std::map<std::string, std::map<std::string, IdleTimes, std::less<>>, std::less<>>;
  using Work = std::map<std::string, WorkTimes, std::less<>>;

  // `owner` submitted to the ring at `now`, which ends the stretch it sat empty, if it was.
  void submitted(std::string_view owner, Clock::time_point now);
  // `submissions` of `owner`'s retired, having held the ring for `held` between them.
  void worked(std::string_view owner, uint64_t submissions, Clock::duration held);
  // The ring emptied at `now`, after `owner`'s work.
  void emptied(std::string_view owner, Clock::time_point now);
  // The stretch the ring has sat empty is not counted, as when one spans a suspend or a reset.
  void forget() { idleSince_.reset(); }

  // The stretches counted, each when it ended, and each program's work.
  const Idle &idle() const { return idle_; }
  const Work &work() const { return work_; }

  // How long the ring has been empty, and the owner of the work that ran last; nothing while it
  // holds work, or before it has run any since it was made or last forgot.
  struct IdleNow {
    Clock::duration since;
    const std::string *after;
  };
  std::optional<IdleNow> idleNow() const;

  // Fills `into` for a ring the driver calls `name`, which holds `pending` submissions.
  void sample(::GpuRingSample::Builder into, const char *name, uint32_t pending) const;

private:
  Idle idle_;
  Work work_;
  std::optional<Clock::time_point> idleSince_;
  std::string idleAfter_;
};
} // namespace desktop::gpuservice
