/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The pins a devicetree connects a device to
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <devicetree.rpc.h>
#include <string>

namespace desktop::drivers {
// Both go through the driver of the GPIO controller the pin is on, and wait a while for one that
// has not started yet. `name` is the device's, for the log, which says why either fails.

// Connects the device to its pins, as its node's default state asks (DevicetreeNode.pins). Done for
// a node that asks for none.
base::Async<bool> selectPins(base::Executor &executor, std::string name,
                             rpc::DevicetreeNode::Client &node);

// Drives the first pin `property` of the node names, as asserted or not, whichever level that is.
// kNotFound if the node names none.
base::Async<SystemCallError> drivePin(base::Executor &executor, std::string name,
                                      rpc::DevicetreeNode::Client &node, const char *property,
                                      bool asserted);
} // namespace desktop::drivers
