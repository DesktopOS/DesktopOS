/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A wireless card's temperature
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../sensors/sensors.h"
#include "radio.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/clock.h>
#include <base/executor.h>
#include <optional>

struct ifnet;

namespace desktop::wireless {

// Answers the `sensors` class for a card whose firmware measures its own temperature. See
// drivers/sensors.md.
class Thermometer {
public:
  // Has the firmware measure, holding the kernel lock and able to sleep: positive with the
  // temperature in degrees Celsius, zero while no firmware is running to ask, and negative when it
  // was asked and did not answer.
  using Measure = int (*)(ifnet *interface, int *celsius);

  Thermometer(base::Executor &executor, Radio &radio, Measure measure)
      : executor_(executor), radio_(radio), measure_(measure), lock_(executor),
        provider_(executor, [this] { return read(); }) {}

  // Takes a connection to the class.
  void serve(base::Channel client) { provider_.serve(std::move(client)); }

private:
  base::Async<sensors::Report> read();

  base::Executor &executor_;
  Radio &radio_;
  Measure measure_;

  // Held for each reading, so callers arriving together share one measurement. The last one is
  // unset while the radio is off.
  base::AsyncMutex lock_;
  std::optional<int> celsius_;
  base::MonotonicClock::time_point measuredAt_;
  bool failed_ = false;

  sensors::Provider provider_;
};
} // namespace desktop::wireless
