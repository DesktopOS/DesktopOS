/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Coroutines for host tests
 *   Desktop Drivers
 **********************************************************/
#pragma once
namespace desktop::base {

// The base library's link through its executor's queue, which the simulated one does not need.
class ReadyLink {};
} // namespace desktop::base
