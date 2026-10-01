/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Firmware interface for drivers
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>

namespace desktop::drivers {
// A channel speaking Acpi (services/acpi/acpi.capnp), opened through the device registry as
// `firmware/0`, or an invalid channel on a machine without ACPI or a process without a bootstrap
// channel.
//
// For drivers whose device's description is partly in the namespace and not in what the Device
// Manager passes: an I2C controller's children, or a device-specific method's answer.
base::Async<base::Channel> openFirmware(base::Executor &executor);
} // namespace desktop::drivers
