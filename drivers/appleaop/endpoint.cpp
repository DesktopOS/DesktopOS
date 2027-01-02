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
#include "endpoint.h"

#include <cstring>
#include <utility>

namespace desktop::apple_aop {
namespace {
// What an entry is about. Of its reports, only what it announces is for anything here.
constexpr uint8_t kReport = 0x00;
constexpr uint8_t kAsks = 0x10;
constexpr uint8_t kAnswers = 0x20;

constexpr uint16_t kAnnounced = 0xc0;
constexpr uint16_t kCall = 0x20;

// An answer's tag says which call it is to, and there are so many.
constexpr uint16_t kTags = 8;

#pragma pack(push, 1)
// What every entry begins with: which one it is, and what it is about.
struct Header {
  uint8_t version;
  uint16_t sequence;
  uint8_t reserved0[5];
  uint64_t time;

  uint32_t length;
  uint8_t bodyVersion;
  uint8_t category;
  uint16_t subject;
  uint16_t tag;
  uint8_t reserved1[10];
  uint32_t inlineLength;
};
static_assert(sizeof(Header) == 40);

struct Announcement {
  char name[20];
  uint32_t reserved0;
  uint32_t result;
  uint32_t reserved1;
  uint32_t channel;
  uint32_t reserved2[2];
};
static_assert(sizeof(Announcement) == 44);
#pragma pack(pop)

constexpr uint8_t kVersion = 2;
constexpr uint8_t kBodyVersion = 2;

// An entry in the driver's ring.
constexpr uint32_t kNotice = 0;

template <typename Value> std::optional<Value> read(std::span<const uint8_t> bytes) {
  if (bytes.size() < sizeof(Value)) {
    return std::nullopt;
  }
  Value value;
  std::memcpy(&value, bytes.data(), sizeof(value));
  return value;
}
} // namespace

Endpoint::Endpoint(Host host)
    : host_(std::move(host)),
      rings_({.allocate = host_.allocate,
              .send = host_.send,
              .fence = host_.fence,
              .take = [this](const rtkit::Rings::Entry &entry) { return handle(entry); }}) {}

bool Endpoint::handle(const rtkit::Rings::Entry &entry) {
  auto header = read<Header>(entry.bytes);
  if (!header) {
    return rings_.fail("an entry too short to say what it is");
  }
  auto payload = std::span(entry.bytes).subspan(sizeof(Header));
  if ((header->category == kReport) && (header->subject == kAnnounced)) {
    auto announced = read<Announcement>(payload);
    if (!announced) {
      return rings_.fail("a service with no name");
    }
    host_.announced(
        announced->channel,
        std::string(announced->name, strnlen(announced->name, sizeof(announced->name))));
  } else if ((header->category == kAnswers) && done_ && (header->tag == tag_)) {
    auto result = read<uint32_t>(payload);
    if (!result) {
      return rings_.fail("an answer with no result");
    }
    std::exchange(done_, nullptr)(*result);
  }
  return true;
}

bool Endpoint::call(uint32_t channel, std::span<const uint8_t> input, Done done) {
  if (!rings_.ready()) {
    return false;
  }
  tag_ = tag_ % kTags + 1;
  Header header{};
  header.version = kVersion;
  header.sequence = sequence_++;
  header.length = static_cast<uint32_t>(input.size());
  header.bodyVersion = kBodyVersion;
  header.category = kAsks;
  header.subject = kCall;
  header.tag = tag_;
  done_ = std::move(done);
  if (!rings_.put(channel, kNotice, {reinterpret_cast<const uint8_t *>(&header), sizeof(header)},
                  input)) {
    done_ = nullptr;
    return false;
  }
  return true;
}
} // namespace desktop::apple_aop
