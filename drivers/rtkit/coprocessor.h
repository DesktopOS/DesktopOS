/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple's coprocessors
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "protocol.h"

#include <base/async.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <cstdint>
#include <deque>
#include <device.rpc.h>
#include <devicetree.rpc.h>
#include <functional>
#include <map>
#include <optional>
#include <string>

// One of an Apple processor's coprocessors, through its mailbox: what a driver whose device is
// behind one shares. See drivers/rtkit/README.md.
namespace desktop::rtkit {
// A window of a device's registers, mapped for as long as this lasts.
class Registers {
public:
  Registers() = default;
  Registers(base::Pageset pages, uint64_t offset, uint64_t size);

  volatile uint8_t *base() const { return base_; }
  size_t size() const { return size_; }

private:
  base::Pageset pages_;
  base::Vmar mapping_;
  volatile uint8_t *base_ = nullptr;
  size_t size_ = 0;
};

// Window `index` of the device's, from the Device Manager. Empty if it has no such window.
base::Async<Registers> window(rpc::DeviceManager::Client &manager, uint32_t index);

// The registers of what the device's `property` names, and its interrupt if it has one. See
// services/devicetree/devicetree.md#companions.
struct Companion {
  Registers registers;
  base::Interrupt interrupt;
};
base::Async<std::optional<Companion>> companion(rpc::DevicetreeNode::Client &node,
                                                rpc::DeviceManager::Client &manager,
                                                const char *property);

// Everything runs on the executor's thread. It is made once for a device and never destroyed, since
// what waits for its messages refers to it.
class Coprocessor {
public:
  // `mailbox` is the device's `mboxes`. `name` is the device's, for the log.
  Coprocessor(base::Executor &executor, std::string name, Companion mailbox, Host host);

  // Wakes it, once whatever runs it has been turned on, and returns when it is ready for its own
  // endpoints. False if it does not wake, for the reason failure() gives.
  base::Async<bool> start();

  // Puts it to sleep, after which it no longer writes to memory and can be stopped.
  base::Async<bool> stop();

  // Starts one of its own endpoints, whose messages go to `taker`.
  bool open(uint32_t endpoint, std::function<void(uint64_t)> taker);
  void send(uint32_t endpoint, uint64_t data);

  // Called once if it crashes or breaks the protocol, after which it answers nothing.
  void onFailure(std::function<void()> failed) { failed_ = std::move(failed); }
  const std::string &failure() const { return failure_; }

private:
  base::Task pump();
  base::Task retry();
  void receive();
  void push(const Message &message);
  bool flush();
  void check();
  base::Async<bool> until(std::function<bool()> reached, const char *what);

  base::Executor &executor_;
  std::string name_;
  Companion mailbox_;
  Protocol protocol_;
  std::string failure_;
  std::function<void()> failed_;
  bool pumping_ = false;
  std::map<uint32_t, std::function<void(uint64_t)>> takers_;

  // What the mailbox had no room for, and whether something is waiting for room.
  std::deque<Message> waiting_;
  bool retrying_ = false;
};
} // namespace desktop::rtkit
