/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPIO interrupt signal
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/event.h>
#include <base/system/object.h>
#include <stdint.h>

namespace desktop::drivers {

// The user signal a GPIO controller sets on a pin's event end each time the pin fires. See
// drivers/gpio.capnp.
inline constexpr uint32_t kGpioFired = userSignal(0);

// Whether whoever claimed a pin has closed the event it was given, as a driver that ended has. The
// pin can then be claimed again.
inline bool claimEnded(const base::Event &event) { return !event.signalPeer(0, 0); }
} // namespace desktop::drivers
