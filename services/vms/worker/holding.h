/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Keeping the display on
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/event.h>
#include <base/executor.h>

namespace desktop::vms::worker {

// Keeps the display on for `reason` while a window of Linux's shows, until what this gives closes
// (services/power.md#holding-the-machine-awake). Invalid where Power would not.
base::Async<base::Event> holdDisplay(base::Executor &executor, const char *reason);
} // namespace desktop::vms::worker
