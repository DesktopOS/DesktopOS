/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the devicetree says of a PCI function
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <map>
#include <optional>
#include <pci.rpc.h>
#include <string>
#include <vector>

namespace desktop::drivers {
// A node's properties by name, as the devicetree has them: numbers are big-endian, and text ends in
// a zero byte.
using Properties = std::map<std::string, std::vector<uint8_t>, std::less<>>;

// Those of the properties `names` that the function's node has. Nothing for a function the
// devicetree does not describe.
base::Async<std::optional<Properties>> readNode(base::Executor &executor,
                                                rpc::PciFunction::Client &function,
                                                std::vector<std::string> names);

// A property that is text, empty if there is none.
std::string textOf(const Properties &properties, const char *name);
} // namespace desktop::drivers
