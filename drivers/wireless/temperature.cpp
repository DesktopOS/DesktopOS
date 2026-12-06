/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A wireless card's temperature
 *   Desktop Drivers
 **********************************************************/
#include "temperature.h"

#include <base/clock.h>
#include <base/log.h>
#include <chrono>

namespace desktop::wireless {
namespace {
// How long a measurement is kept, so that a caller sampling every second does not keep waking a
// card that is saving power.
constexpr auto kPeriod = std::chrono::seconds(5);
} // namespace

// On a thread of its own, so it does not wait behind a scan or join on the control thread.
//
// Firmware that does not take the command can stop on it, which restarts the radio and drops the
// network. So a command that fails is the last, unless the machine suspended under it.
base::Async<sensors::Report> Thermometer::read() {
  auto held = co_await lock_.lock();

  auto now = base::MonotonicClock::now();
  if (!failed_ && !radio_.asleep() && (!celsius_ || now - measuredAt_ >= kPeriod)) {
    int celsius = 0;
    int outcome = 0;
    co_await LayerCall(
        executor_, [&] { outcome = measure_(radio_.interface(), &celsius); },
        LayerCall::kOwnThread);

    celsius_ = outcome > 0 ? std::optional(celsius) : std::nullopt;
    measuredAt_ = now;
    if (outcome < 0 && !radio_.asleep()) {
      base::logWarning("%s did not measure its temperature, and is not asked again.",
                       radio_.name().c_str());
      failed_ = true;
    }
  }

  sensors::Report report{"Wi-Fi", {}};
  if (celsius_ && !radio_.asleep()) {
    report.readings.push_back({.name = "Card",
                               .kind = ::SensorKind::TEMPERATURE,
                               .value = int64_t{*celsius_} * 1000,
                               .text = {},
                               .high = {},
                               .critical = {}});
  }
  co_return report;
}
} // namespace desktop::wireless
