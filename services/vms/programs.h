/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The host's commands that programs in Linux run
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <settings/sandbox.h>
#include <string>
#include <thread>

// Runs the commands that programs in a guest ask for with `desktop`, for the `linux` command that
// allowed it, under a sandbox profile narrowed to what the guest was given. See
// services/vms.md#desktop-commands-in-linux.
namespace desktop::vms {

// Takes each command from `commands`, a HostCommands channel (vms.capnp), and runs it under
// `profile`, on a thread of its own, until the far end closes.
std::thread serveCommands(base::Channel commands, settings::sandbox::Profile profile);

// Tells every command that runs that its terminal is gone, as this process ends. From any thread.
void hangUpCommands();

// What `desktop --help` prints for a guest's programs, whose commands run under `profile`, already
// narrowed to what the guest has.
std::string guideTo(const settings::sandbox::Profile &profile);
} // namespace desktop::vms
