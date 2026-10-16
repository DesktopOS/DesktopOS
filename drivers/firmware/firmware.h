/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Firmware interface for drivers
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <cstdint>
#include <string>

namespace desktop::drivers {
// For drivers whose device's description is partly elsewhere than what the Device Manager passes:
// in the ACPI namespace, or in another device the firmware connects it to. Each opens the device
// registry for itself.

// A channel speaking Acpi (services/acpi/acpi.capnp), opened as `firmware/0`, or an invalid channel
// on a machine without ACPI or a process without a bootstrap channel.
base::Async<base::Channel> openFirmware(base::Executor &executor);

// The device of `deviceClass` whose firmware name is `firmwareName`, such as the GPIO controller
// a device's interrupt names, waiting up to `patience` microseconds for its driver to bind. An
// invalid channel if none appears.
base::Async<base::Channel> openByFirmwareName(base::Executor &executor, std::string deviceClass,
                                              std::string firmwareName, uint64_t patience);
} // namespace desktop::drivers
