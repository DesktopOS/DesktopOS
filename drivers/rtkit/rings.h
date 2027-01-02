/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The rings a coprocessor shares with its driver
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
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

// How some endpoints of a coprocessor and its driver pass each other more than a message holds:
// through two rings in memory they share, whose entries a message announces. Without the mailbox:
// what arrives goes in, and what to send comes out. See drivers/rtkit/README.md#rings.
namespace desktop::rtkit {
// Memory both reach, by the address here and by the coprocessor's.
struct Shared {
  uint8_t *bytes = nullptr;
  uint64_t address = 0;
};

class Rings {
public:
  // What is in a ring: which of an endpoint's channels it is of, its kind, and the rest, whose form
  // is the channel's.
  struct Entry {
    uint32_t channel = 0;
    uint32_t kind = 0;
    std::vector<uint8_t> bytes;
  };

  struct Host {
    // Memory that stays for good, zeroed, or nothing.
    std::function<std::optional<Shared>(size_t size)> allocate;
    std::function<void(uint64_t message)> send;

    // Has what the coprocessor wrote be read after what said it was there, and the other way
    // around.
    std::function<void()> fence;

    // Takes an entry. False, with why in Rings::fail, for one that makes no sense.
    std::function<bool(const Entry &entry)> take;
  };

  explicit Rings(Host host) : host_(std::move(host)) {}

  // Starts, once the coprocessor has the endpoint running.
  void start();

  // Takes a message. False for one that makes no sense, after which nothing more should be sent.
  bool take(uint64_t message);

  // Whether entries can be put.
  bool ready() const { return ready_; }

  // Puts an entry that begins with `header` in the ring and says so. False if there is no room.
  bool put(uint32_t channel, uint32_t kind, std::span<const uint8_t> header,
           std::span<const uint8_t> payload);

  // Keeps why something made no sense, and returns false.
  bool fail(const char *why);
  const std::string &failure() const { return failure_; }

private:
  // One of the two, whose reader and writer each say how far they are in the memory before it.
  struct Ring {
    uint8_t *header = nullptr;
    uint8_t *entries = nullptr;
    uint32_t size = 0;
  };

  bool give(uint64_t message);
  bool place(uint64_t message, Ring &ring);
  bool receive();
  bool next(std::optional<Entry> &entry);

  Host host_;
  std::optional<Shared> memory_;
  size_t memorySize_ = 0;
  uint16_t memoryTag_ = 0;
  Ring sending_;
  Ring receiving_;
  bool ready_ = false;
  std::string failure_;
};
} // namespace desktop::rtkit
