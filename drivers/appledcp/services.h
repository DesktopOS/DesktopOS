/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The services of a Mac's display coprocessor
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the display driver of Asahi Linux, drivers/gpu/drm/apple, under its MIT license.
 * Copyright 2021 Alyssa Rosenzweig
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
#include "../rtkit/rings.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

// How a coprocessor and its driver use each other's services, other than those of calls.h: on each
// of some endpoints it announces services by name, and a service and the driver call each other
// through the endpoint's rings. Without the mailbox: what arrives goes in, and what to send comes
// out. See drivers/README.md#a-macs-hdmi-port.
namespace desktop::apple_dcp {
class Services {
public:
  // One it has announced, and the channel it is called on.
  struct Service {
    uint32_t channel = 0;
    std::string name;
    std::string provider;
    int64_t unit = 0;
  };

  using Shared = rtkit::Shared;

  struct Host {
    // Memory that stays for good, zeroed, or nothing.
    std::function<std::optional<Shared>(size_t size)> allocate;
    std::function<void(uint64_t message)> send;

    // Has what the coprocessor wrote be read after what said it was there, and the other way
    // around.
    std::function<void()> fence;

    std::function<void(const Service &service)> announced;
    std::function<void(uint32_t channel)> withdrawn;

    // A service calls a function of the driver's. The output is as large as the input, and zeroed.
    // Returns how many milliseconds to keep the service waiting for it.
    std::function<uint32_t(uint32_t channel, uint32_t function, std::span<const uint8_t> input,
                           std::span<uint8_t> output)>
        asked;

    // Calls `then` once so many milliseconds have passed.
    std::function<void(uint32_t milliseconds, std::function<void()> then)> later;
  };

  // Called once a call returns, with its output, or with `returned` false if it was refused.
  using Done = std::function<void(bool returned, std::span<const uint8_t> output)>;

  // It stays where it is made.
  explicit Services(Host host);
  Services(const Services &) = delete;

  // Starts, once the coprocessor has the endpoint running.
  void start() { rings_.start(); }

  // Takes a message. False for one that makes no sense, after which nothing more should be sent.
  bool take(uint64_t message) { return rings_.take(message); }

  // Whether calls can be made, and services be announced.
  bool ready() const { return rings_.ready(); }

  // Calls a function of a service's, one of a group, with `size` bytes that begin with `input`. Its
  // output is no longer. False, with nothing called, while another call has not returned, or if it
  // does not fit.
  bool call(uint32_t channel, uint16_t group, uint32_t command, std::span<const uint8_t> input,
            size_t size, Done done);

  // The most a call can take.
  static constexpr size_t kLargestCall = 0x8100;

  // Why the last message made no sense.
  const std::string &failure() const { return rings_.failure(); }

private:
  using Entry = rtkit::Rings::Entry;

  struct Call {
    uint16_t tag = 0;
    uint32_t channel = 0;
    uint16_t group = 0;
    uint32_t command = 0;
    size_t size = 0;
    Done done;
  };

  bool handle(const Entry &entry);
  void announce(uint32_t channel, std::span<const uint8_t> payload);
  bool finish(uint16_t tag, std::span<const uint8_t> payload);
  bool answer(const Entry &entry, uint16_t tag, std::span<const uint8_t> payload);
  bool put(uint32_t channel, uint32_t kind, uint8_t category, uint16_t subject, uint16_t tag,
           std::span<const uint8_t> payload);

  Host host_;
  rtkit::Rings rings_;
  uint16_t sequence_ = 0;

  // What a call is made with, and its output, and the one that has not returned.
  std::optional<Shared> input_;
  std::optional<Shared> output_;
  std::optional<Call> call_;
  uint8_t calls_ = 0;
  std::vector<uint32_t> channels_;
};
} // namespace desktop::apple_dcp
