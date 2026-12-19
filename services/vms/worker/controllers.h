/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Game controllers in Linux
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <base/executor.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace desktop::vms::worker {

// The computer's game controllers as Linux has them (services/vms.md#game-controllers). Each is a
// connection to the agent, which makes a HID device of the same identity and reports there, so
// Linux's own drivers and programs find the controller they know: what it sends goes to Linux while
// a program there has a controller open, and what Linux asks of it and sends it comes back
// (services/vms/agent.md#controllers).
//
// While a person plays, which the buttons and sticks say, the display is kept on: the host does not
// count a controller as its own input, and a game need not ask for that.
//
// Everything runs on the executor it is given, and is called from its thread.
class Controllers {
public:
  // `connect` connects the far end of a controller's channel to the agent.
  Controllers(base::Executor &executor, std::function<void(ChannelHandle channel)> connect);
  ~Controllers();
  Controllers(const Controllers &) = delete;
  Controllers &operator=(const Controllers &) = delete;

  // Gives Linux a controller, which speaks HidDevice, until it is unplugged. One given before start
  // waits for it.
  void add(base::Channel device);

  // The guest has been made, and may be connected to.
  void start();

  // Whether the guest is paused, while which nothing is read.
  void setPaused(bool paused);

private:
  class Link;

  // A person did something on a controller.
  void played();
  base::Task hold();

  base::Executor &executor_;
  std::function<void(ChannelHandle channel)> connect_;
  bool started_ = false;
  bool paused_ = false;
  std::vector<base::Channel> waiting_;
  std::vector<std::weak_ptr<Link>> links_;

  // When a person last did something, in microseconds on the monotonic clock, and whether the
  // display is kept on for it.
  uint64_t playedAt_ = 0;
  bool holding_ = false;
};
} // namespace desktop::vms::worker
