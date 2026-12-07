/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Measuring the steps of a suspend to idle
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <base/commandline.h>
#include <base/log.h>
#include <base/system.h>
#include <base/system/system.h>
#include <charconv>
#include <chrono>
#include <optional>
#include <stdio.h>
#include <string>

namespace desktop::base {

// Finds the step of a suspend to idle that keeps the processor package out of its deep idle states.
// With `suspendprobe=5` on the boot command line, whoever takes a step then calls begin, waits
// period(), five seconds, and calls report, which logs the share of them the package spent in each
// state. See kernel/suspend.md#finding-what-holds-the-package.
class SuspendProbe {
public:
  // The longest wait after each step, since there are dozens.
  static constexpr std::chrono::seconds kLongest{60};

  SuspendProbe() {
    auto option = commandLineOption("suspendprobe").value_or("");
    unsigned seconds = 0;
    auto parsed = std::from_chars(option.data(), option.data() + option.size(), seconds);
    if ((parsed.ec == std::errc()) && (parsed.ptr == option.data() + option.size())) {
      period_ = std::min(std::chrono::seconds(seconds), kLongest);
    }
  }

  // Whether the option asks for this; nothing is to wait otherwise.
  bool wanted() const { return period_.count() != 0; }
  std::chrono::seconds period() const { return period_; }

  void begin() { before_ = read(); }

  // `step` completes "Suspend probe, ...", such as "after pci00:14.0".
  void report(const std::string &step) const {
    auto after = read();
    if (!before_ || !after || (after->up <= before_->up)) {
      logInfo("Suspend probe, %s: this processor does not count its package's idle states.",
              step.c_str());
      return;
    }

    std::string text;
    const auto &earlier = before_->info;
    for (uint32_t i = 0; i < after->info.idleStateCount; ++i) {
      const auto &state = after->info.idleStates[i];
      // A state not entered before begin was left out of what it read.
      auto *end = earlier.idleStates + earlier.idleStateCount;
      auto *same = std::find_if(earlier.idleStates, end,
                                [&](const auto &other) { return other.state == state.state; });
      auto spent = state.microseconds - ((same == end) ? 0 : same->microseconds);
      char part[48];
      snprintf(part, sizeof(part), "%sC%u %llu%%", text.empty() ? "" : ", ", state.state,
               static_cast<unsigned long long>(spent * 100 / (after->up - before_->up)));
      text += part;
    }
    logInfo("Suspend probe, %s: the package in %s.", step.c_str(),
            text.empty() ? "no idle state" : text.c_str());
  }

private:
  struct Reading {
    SystemPackageInfo info;
    uint64_t up;
  };

  static std::optional<Reading> read() {
    Reading reading = {};
    if (systemPackageInfo(&reading.info, &reading.up) != SystemCallError::kSuccess) {
      return std::nullopt;
    }
    return reading;
  }

  std::chrono::seconds period_{0};
  std::optional<Reading> before_;
};
} // namespace desktop::base
