/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Frames of contacts waiting to be read
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "contacts.h"

#include <base/executor.h>
#include <base/waiters.h>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>

namespace desktop::hid {
// The frames a touchpad or touchscreen has sent until a reader takes them.
struct ContactQueue {
  explicit ContactQueue(base::Executor &executor) : ready(executor) {}

  // How many frames wait for a reader. The oldest makes room for one more.
  static constexpr size_t kBuffered = 512;

  // Whether the device is there. Reads fail once it is not.
  bool online = false;
  std::deque<ContactFrame> frames;

  // When each frame's last report arrived, in the same order.
  std::deque<uint64_t> arrivals;

  // Reads waiting for a frame, woken when one is queued and when the device goes.
  base::Waiters ready;

  void signal() { ready.notify(); }
  void push(ContactFrame frame, uint64_t arrived) {
    if (frames.size() == kBuffered) {
      pop();
    }
    frames.push_back(std::move(frame));
    arrivals.push_back(arrived);
  }
  void pop() {
    frames.pop_front();
    arrivals.pop_front();
  }
};
} // namespace desktop::hid
