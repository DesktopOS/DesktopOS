/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Firmware interface for drivers
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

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

// The first device of `deviceClass`, once one is bound, however long that takes: for a driver that
// makes use of another's device where the machine has one. An invalid channel if the registry goes.
base::Async<base::Channel> openByClass(base::Executor &executor, std::string deviceClass);

// A device's _DSD properties, as ACPI's Device Properties UUID lays them out (daffd814-...): the
// integers and strings among them by name, and the children its Hierarchical Data Extension
// (dbb8e3e6-...) names, in its order, each with the absolute path of the package holding the
// child's own properties, which readProperties reads the same way. Linux reads these as a device's
// firmware node properties.
struct DeviceProperties {
  std::map<std::string, uint64_t> integers;
  std::map<std::string, std::string> strings;
  std::vector<std::pair<std::string, std::string>> children;
};

// The properties at `path`: a device, whose _DSD is read, or a child's package. Empty where there
// are none, and where the ACPI service could not evaluate the object.
base::Async<DeviceProperties> readProperties(rpc::Acpi::Client &acpi, std::string path);
} // namespace desktop::drivers
