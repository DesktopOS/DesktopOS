/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPIO interrupt signal
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/system/object.h>
#include <stdint.h>

namespace desktop::drivers {

// The user signal a GPIO controller sets on a pin's event end each time the pin fires. See
// drivers/gpio.capnp.
inline constexpr uint32_t kGpioFired = userSignal(0);
} // namespace desktop::drivers
