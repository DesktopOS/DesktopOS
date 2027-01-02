/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The parts that serve a device alone
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/interrupt.h>
#include <device.rpc.h>
#include <devicetree.rpc.h>
#include <optional>
#include <vector>

namespace desktop::drivers {
// What the device's `property` names: its first registers, its interrupt if it has one, and its own
// node, which speaks DevicetreeNode. See services/devicetree/devicetree.md#companions.
struct Companion {
  Registers registers;
  base::Interrupt interrupt;
  base::Channel node;
};
base::Async<std::optional<Companion>> companion(rpc::DevicetreeNode::Client &node,
                                                rpc::DeviceManager::Client &manager,
                                                const char *property);

// A property of a node that is a list of numbers, or nothing if it does not have it.
base::Async<std::optional<std::vector<uint32_t>>> cells(rpc::DevicetreeNode::Client &node,
                                                        const char *property);
} // namespace desktop::drivers
