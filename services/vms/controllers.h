/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The computer's game controllers
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <device.rpc.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace desktop::vms::manager {

// The HID devices that are game controllers, by the collections the device registry lists each
// with: a joystick or a gamepad, and nothing whose input the system withholds from programs. The
// service alone can open a HID device, and gives a guest's worker the controllers it picks, so a
// worker taken over from within Linux reaches no security key. See
// services/vms.md#game-controllers.
class Controllers {
public:
  // Calls `changed` whenever what `names` gives has.
  Controllers(base::Executor &executor, std::function<void()> changed);

  // Follows the device registry, from the first call on.
  void start();

  // The registry's names of those there are. No device that comes later has a name one had.
  const std::vector<std::string> &names() const { return names_; }

  // A connection to one, speaking HidDevice, or an invalid channel where it has gone.
  base::Async<base::Channel> open(std::string name);

private:
  base::Task watch();

  base::Executor &executor_;
  std::function<void()> changed_;
  bool started_ = false;
  std::unique_ptr<base::rpc::Client> transport_;
  std::vector<std::string> names_;
};
} // namespace desktop::vms::manager
