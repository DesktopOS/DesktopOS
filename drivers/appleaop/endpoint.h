/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What the always-on processor of a Mac offers
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the AOP driver of Asahi Linux, drivers/soc/apple/aop.rs, under its MIT license.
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

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>

// How the always-on processor and its driver use each other's services: on each of some endpoints
// it announces services by name, which the driver calls through the endpoint's rings. Without the
// mailbox: what arrives goes in, and what to send comes out. See
// drivers/audio.md#a-macs-microphones.
namespace desktop::apple_aop {
class Endpoint {
public:
  struct Host {
    // These three are as rtkit::Rings has them.
    std::function<std::optional<rtkit::Shared>(size_t size)> allocate;
    std::function<void(uint64_t message)> send;
    std::function<void()> fence;

    // It has a service, which is called on `channel`.
    std::function<void(uint32_t channel, const std::string &name)> announced;
  };

  // Called once a call returns, with its result, where 0 is good.
  using Done = std::function<void(uint32_t result)>;

  // It stays where it is made.
  explicit Endpoint(Host host);
  Endpoint(const Endpoint &) = delete;

  // Starts, once the coprocessor has the endpoint running.
  void start() { rings_.start(); }

  // Takes a message. False for one that makes no sense, after which nothing more should be sent.
  bool take(uint64_t message) { return rings_.take(message); }

  // Calls a service. False, with nothing called, if it is not ready or what it takes does not fit.
  // The answer to a call before this one is then no longer waited for.
  bool call(uint32_t channel, std::span<const uint8_t> input, Done done);

  // Why the last message made no sense.
  const std::string &failure() const { return rings_.failure(); }

private:
  bool handle(const rtkit::Rings::Entry &entry);

  Host host_;
  rtkit::Rings rings_;
  uint16_t sequence_ = 0;

  // The call that has not returned.
  uint16_t tag_ = 0;
  Done done_;
};
} // namespace desktop::apple_aop
