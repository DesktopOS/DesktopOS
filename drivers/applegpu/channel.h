/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Channels to and from an Apple GPU's firmware
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the GPU driver of Asahi Linux, drivers/gpu/drm/asahi, under its MIT license.
 * Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include "firmware.h"
#include "memory.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

namespace desktop::apple_gpu {
// A channel the driver writes to. Its messages are counted from one, so what has been taken can be
// waited for.
template <typename Message, typename State = firmware::ChannelState> class Sender {
public:
  // The firmware caches the messages of most channels (`messages`), and never the state.
  Sender(Heap &states, Heap &messages, uint32_t capacity)
      : state_(states.allocate(sizeof(State))),
        ring_(messages.allocate(capacity * sizeof(Message))), capacity_(capacity) {}

  firmware::ChannelRing where() const { return {state_.address(), ring_.address()}; }

  // The message's number, or nothing if the firmware has yet to take the last `capacity - 1`.
  std::optional<uint64_t> put(const Message &message) {
    auto next = (writeAt_ + 1) % capacity_;
    if (next == readAt()) {
      return std::nullopt;
    }
    std::memcpy(ring_.bytes() + writeAt_ * sizeof(Message), &message, sizeof(Message));
    sync();
    store(state_.as<State>().writeAt, next);
    sync();
    writeAt_ = next;
    return ++sent_;
  }

  // Whether there is room for the messages of a submission.
  bool room() const {
    constexpr uint32_t kRoom = 8;
    return (readAt() + capacity_ - writeAt_ - 1) % capacity_ >= kRoom;
  }

  // The number of the last message the firmware has taken.
  uint64_t taken() const { return sent_ - (writeAt_ + capacity_ - readAt()) % capacity_; }

private:
  // What the firmware writes is not to be trusted with more than the ring.
  uint32_t readAt() const { return load(state_.as<State>().readAt) % capacity_; }

  Block state_;
  Block ring_;
  uint32_t capacity_;
  uint32_t writeAt_ = 0;
  uint64_t sent_ = 0;
};

// One the firmware writes to, or `kRings` of them whose states and messages are in a row.
template <typename Message, size_t kRings = 1> class Receiver {
public:
  Receiver(Heap &shared, uint32_t capacity)
      : states_(shared.allocate(kRings * sizeof(firmware::ChannelState))),
        ring_(shared.allocate(kRings * capacity * sizeof(Message))), capacity_(capacity) {}

  firmware::ChannelRing where() const { return {states_.address(), ring_.address()}; }

  std::optional<Message> take(size_t ring = 0) {
    auto &state = states_.as<firmware::ChannelState>(ring * sizeof(firmware::ChannelState));
    auto &at = readAt_[ring];
    if (load(state.writeAt) % capacity_ == at) {
      return std::nullopt;
    }
    Message message;
    std::memcpy(&message, ring_.bytes() + (ring * capacity_ + at) * sizeof(Message),
                sizeof(Message));
    at = (at + 1) % capacity_;
    sync();
    store(state.readAt, at);
    return message;
  }

private:
  Block states_;
  Block ring_;
  uint32_t capacity_;
  std::array<uint32_t, kRings> readAt_{};
};
} // namespace desktop::apple_gpu
