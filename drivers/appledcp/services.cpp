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
#include "services.h"

#include "attributes.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace desktop::apple_dcp {
namespace {
// A message's kind is its highest 16 bits. The driver says that it is there, is asked for memory,
// is told where in it each ring is, and says to start.
constexpr unsigned kKindShift = 48;
constexpr uint64_t kHello = 0x80;
constexpr uint64_t kHelloBack = 0xa0;
constexpr uint64_t kWantMemory = 0x89;
constexpr uint64_t kMemory = 0xa1;
constexpr uint64_t kSendingRing = 0x8a;
constexpr uint64_t kReceivingRing = 0x8b;
constexpr uint64_t kStart = 0xa3;
constexpr uint64_t kStarted = 0x86;
constexpr uint64_t kSent = 0xa2;
constexpr uint64_t kReceived = 0x85;

// What its other bits are, where sizes and places are in units of 64 bytes.
constexpr uint64_t kField = 0xffff;
constexpr unsigned kSizeShift = 16;
constexpr unsigned kPlaceShift = 32;
constexpr size_t kUnit = 64;

// A ring's header: the size of what follows it, and how far its reader and its writer are.
constexpr size_t kRingSize = 0x00;
constexpr size_t kRingRead = 0x40;
constexpr size_t kRingWritten = 0x80;
constexpr size_t kRingHeader = 0xc0;

constexpr uint32_t kEntryMagic = 0x20504f49; // "IOP "

// What an entry is: a notice or a call of a service's, a call of the driver's, or the answer to
// either.
constexpr uint32_t kNotice = 0;
constexpr uint32_t kCommand = 3;
constexpr uint32_t kReply = 4;
constexpr uint32_t kNoticeAnswer = 8;

constexpr uint8_t kReport = 0x00;
constexpr uint8_t kAsks = 0x10;
constexpr uint8_t kAnswers = 0x20;
constexpr uint8_t kCommands = 0x30;

constexpr uint16_t kAnnounced = 0x30;
constexpr uint16_t kWithdrawn = 0x32;
constexpr uint16_t kFunction = 0xc0;

constexpr uint32_t kCallMagic = 0x69706378; // "xcpi"

#pragma pack(push, 1)
struct EntryHeader {
  uint32_t magic;
  uint32_t size;
  uint32_t channel;
  uint32_t kind;
};

// What every entry begins with after that: which one it is, and what it is about.
struct Header {
  uint8_t version;
  uint16_t sequence;
  uint8_t reserved0[5];
  uint64_t time;

  uint32_t length;
  uint8_t bodyVersion;
  uint8_t category;
  uint16_t subject;
  uint64_t bodyTime;
  uint16_t tag;
  uint16_t reserved1;
  uint32_t inlineLength;
};
static_assert(sizeof(Header) == 40);

// A call of the driver's, and its answer: where the input and the output are.
struct Command {
  uint32_t failure;
  uint64_t output;
  uint64_t input;
  uint32_t outputSize;
  uint32_t inputSize;
  uint8_t cookies[2];
};
static_assert(sizeof(Command) == 30);

// What the input and the output begin with.
struct CallHeader {
  uint8_t reserved0[2];
  uint16_t group;
  uint32_t command;
  uint32_t size;
  uint32_t magic;
  uint8_t reserved1[48];
};
static_assert(sizeof(CallHeader) == 64);

// A call of a service's, whose input and output follow.
struct Asked {
  uint32_t failure;
  uint32_t reserved0;
  uint32_t function;
  uint32_t size;
  uint32_t magic;
  uint8_t reserved1[48];
};
static_assert(sizeof(Asked) == 68);
#pragma pack(pop)

constexpr uint8_t kVersion = 2;
constexpr uint8_t kBodyVersion = 4;

// The name a service is announced with, before the rest of what is said of it if there is any.
constexpr size_t kNameSize = 32;
constexpr size_t kNothingMore = 36;

template <typename Value> Value read(const uint8_t *at) {
  Value value;
  std::memcpy(&value, at, sizeof(value));
  return value;
}

template <typename Value> std::optional<Value> read(std::span<const uint8_t> bytes) {
  return (bytes.size() >= sizeof(Value)) ? std::optional(read<Value>(bytes.data())) : std::nullopt;
}

template <typename Value> std::span<const uint8_t> bytesOf(const Value &value) {
  return {reinterpret_cast<const uint8_t *>(&value), sizeof(value)};
}

constexpr uint64_t message(uint64_t kind, uint64_t rest = 0) { return (kind << kKindShift) | rest; }
constexpr size_t units(size_t size) { return (size + kUnit - 1) & ~(kUnit - 1); }
} // namespace

bool Services::fail(const char *why) {
  failure_ = why;
  return false;
}

void Services::start() { host_.send(message(kHello)); }

bool Services::take(uint64_t given) {
  switch (given >> kKindShift) {
  case kHelloBack:
    return true;
  case kWantMemory:
    return give(given);
  case kSendingRing:
    return place(given, sending_);
  case kReceivingRing:
    return place(given, receiving_);
  case kStarted:
    ready_ = true;
    return true;
  case kReceived:
    return receive();
  default:
    return fail("a message of no kind there is");
  }
}

bool Services::give(uint64_t given) {
  if (memory_) {
    return fail("for memory twice");
  }
  memorySize_ = ((given >> kSizeShift) & kField) * kUnit;
  memoryTag_ = static_cast<uint16_t>(given & kField);
  memory_ = host_.allocate(memorySize_);
  if (!memory_) {
    return fail("for memory there is none of");
  }
  host_.send(message(kMemory, memory_->address));
  return true;
}

bool Services::place(uint64_t given, Ring &ring) {
  auto at = ((given >> kPlaceShift) & kField) * kUnit;
  auto size = ((given >> kSizeShift) & kField) * kUnit;
  if (!memory_ || ((given & kField) != memoryTag_) || ring.size || (size <= kRingHeader) ||
      (size > memorySize_) || (at > memorySize_ - size)) {
    return fail("a ring where there is no memory");
  }
  host_.fence();
  ring.header = memory_->bytes + at;
  if (read<uint32_t>(ring.header + kRingSize) != size - kRingHeader) {
    return fail("a ring of two sizes");
  }
  ring.entries = ring.header + kRingHeader;
  ring.size = static_cast<uint32_t>(size - kRingHeader);
  if (sending_.size && receiving_.size) {
    host_.send(message(kStart));
  }
  return true;
}

bool Services::receive() {
  if (!receiving_.size) {
    return fail("an entry before there was a ring");
  }
  for (;;) {
    std::optional<Entry> entry;
    if (!next(entry)) {
      return false;
    }
    if (!entry) {
      return true;
    }
    if (!handle(*entry)) {
      return false;
    }
  }
}

// Takes the next entry out of the ring, if there is one. One that did not fit before the ring's end
// has its header there and is at the ring's start, whole.
bool Services::next(std::optional<Entry> &entry) {
  auto at = read<uint32_t>(receiving_.header + kRingRead);
  if (at == read<uint32_t>(receiving_.header + kRingWritten)) {
    return true;
  }
  host_.fence();

  EntryHeader header{};
  auto fits = [&] {
    if ((receiving_.size < sizeof(header)) || (at > receiving_.size - sizeof(header))) {
      return false;
    }
    header = read<EntryHeader>(receiving_.entries + at);
    return (header.magic == kEntryMagic) && (header.size <= receiving_.size - sizeof(header) - at);
  };
  if (!fits()) {
    if (header.magic != kEntryMagic) {
      return fail("something that is no entry");
    }
    at = 0;
    if (!fits()) {
      return fail("an entry larger than the ring");
    }
  }
  entry.emplace();
  entry->channel = header.channel;
  entry->kind = header.kind;
  auto bytes = receiving_.entries + at + sizeof(header);
  entry->bytes.assign(bytes, bytes + header.size);

  auto after = static_cast<uint32_t>(units(at + sizeof(header) + header.size));
  if (after >= receiving_.size) {
    after = 0;
  }
  host_.fence();
  std::memcpy(receiving_.header + kRingRead, &after, sizeof(after));
  return true;
}

// What is not for anything here, as a report of how a service does is not, is left be.
bool Services::handle(const Entry &entry) {
  auto header = read<Header>(std::span(entry.bytes));
  if (!header) {
    return fail("an entry with nothing in it");
  }
  auto payload = std::span(entry.bytes).subspan(sizeof(Header));
  if ((entry.kind == kReply) && (header->category == kAnswers)) {
    return finish(header->tag, payload);
  }

  // A service is announced with what is otherwise a reply's kind.
  if (((entry.kind == kNotice) || (entry.kind == kReply)) && (header->category == kReport)) {
    auto known = std::find(channels_.begin(), channels_.end(), entry.channel);
    if ((header->subject == kAnnounced) && (known == channels_.end())) {
      announce(entry.channel, payload);
    } else if ((header->subject == kWithdrawn) && (known != channels_.end())) {
      channels_.erase(known);
      host_.withdrawn(entry.channel);
    }
    return true;
  }
  if ((entry.kind == kNotice) && (header->category == kAsks) && (header->subject == kFunction)) {
    return answer(entry, header->tag, payload);
  }
  return true;
}

void Services::announce(uint32_t channel, std::span<const uint8_t> payload) {
  if (payload.size() < kNameSize) {
    return;
  }
  Service service{.channel = channel, .name = {}, .provider = {}, .unit = 0};
  auto text = reinterpret_cast<const char *>(payload.data());
  service.name.assign(text, strnlen(text, kNameSize));
  if (payload.size() > kNameSize + kNothingMore) {
    if (auto said = parseAttributes(payload.subspan(kNameSize))) {
      if (auto name = said->find("EPICName")) {
        service.name = name->text;
      }
      if (auto provider = said->find("EPICProviderClass")) {
        service.provider = provider->text;
      }
      service.unit = said->numberOf("EPICUnit", 0);
    }
  }
  channels_.push_back(channel);
  host_.announced(service);
}

bool Services::finish(uint16_t tag, std::span<const uint8_t> payload) {
  auto answered = read<Command>(payload);
  if (!answered || !call_ || (call_->tag != tag)) {
    return fail("the answer to a call nobody made");
  }
  host_.fence();
  auto call = std::move(*call_);
  call_.reset();
  auto header = read<CallHeader>(output_->bytes);
  auto returned = !answered->failure && (header.magic == kCallMagic) &&
                  (header.group == call.group) && (header.command == call.command);
  std::vector<uint8_t> output;
  if (returned) {
    auto bytes = output_->bytes + sizeof(header);
    output.assign(bytes, bytes + std::min<size_t>(header.size, call.size));
  }
  call.done(returned, output);
  return true;
}

bool Services::answer(const Entry &entry, uint16_t tag, std::span<const uint8_t> payload) {
  auto asked = read<Asked>(payload);
  if (!asked || (asked->size > payload.size() - sizeof(Asked))) {
    return fail("a call that is not whole");
  }
  std::vector<uint8_t> output(payload.size());
  std::memcpy(output.data(), payload.data(), sizeof(Asked));
  auto wait =
      host_.asked(entry.channel, asked->function, payload.subspan(sizeof(Asked), asked->size),
                  std::span(output).subspan(sizeof(Asked), asked->size));
  if (wait) {
    host_.later(wait, [this, channel = entry.channel, tag, output = std::move(output)] {
      (void)put(channel, kNoticeAnswer, kAnswers, kFunction, tag, output);
    });
    return true;
  }
  return put(entry.channel, kNoticeAnswer, kAnswers, kFunction, tag, output) ||
         fail("more than there is room to answer");
}

bool Services::call(uint32_t channel, uint16_t group, uint32_t command,
                    std::span<const uint8_t> input, size_t size, Done done) {
  constexpr size_t kMemorySize = sizeof(CallHeader) + kLargestCall;
  if (!ready_ || call_ || (size > kLargestCall) || (input.size() > size)) {
    return false;
  }
  if (!input_) {
    input_ = host_.allocate(kMemorySize);
  }
  if (!output_) {
    output_ = host_.allocate(kMemorySize);
  }
  if (!input_ || !output_) {
    return false;
  }

  CallHeader header{};
  header.group = group;
  header.command = command;
  header.size = static_cast<uint32_t>(size);
  header.magic = kCallMagic;
  std::memset(input_->bytes, 0, sizeof(header) + size);
  std::memcpy(input_->bytes, &header, sizeof(header));
  if (!input.empty()) {
    std::memcpy(input_->bytes + sizeof(header), input.data(), input.size());
  }
  std::memset(output_->bytes, 0, sizeof(header) + size);

  Command where{};
  where.output = output_->address;
  where.input = input_->address;
  where.outputSize = where.inputSize = static_cast<uint32_t>(sizeof(header) + size);

  // The low byte is where the call is among those that have not returned, of which there is one.
  auto tag = static_cast<uint16_t>(calls_++ << 8);
  call_ = Call{tag, channel, group, command, size, std::move(done)};
  if (!put(channel, kCommand, kCommands, kFunction, tag, bytesOf(where))) {
    call_.reset();
    return false;
  }
  return true;
}

// Puts an entry in the ring and says so. False if there is no room for it. An entry that does not
// fit before the ring's end goes to its start, and its header is where it would have been too.
bool Services::put(uint32_t channel, uint32_t kind, uint8_t category, uint16_t subject,
                   uint16_t tag, std::span<const uint8_t> payload) {
  auto read_ = read<uint32_t>(sending_.header + kRingRead);
  auto at = read<uint32_t>(sending_.header + kRingWritten);
  EntryHeader entry{kEntryMagic, static_cast<uint32_t>(sizeof(Header) + payload.size()), channel,
                    kind};
  auto whole = units(sizeof(entry) + entry.size);
  if ((at > sending_.size - sizeof(entry)) || (read_ >= sending_.size)) {
    return false;
  }

  // The writer never catches up with the reader, which would read as a ring with nothing in it.
  auto wraps = (at >= read_) && (whole > sending_.size - at);
  auto room = (at < read_) ? read_ - at - 1 : wraps ? (read_ ? read_ - 1 : 0) : sending_.size - at;
  auto after = (wraps ? 0 : at) + whole;
  if ((whole > room) || ((after == sending_.size) && !read_)) {
    return false;
  }
  if (wraps) {
    std::memcpy(sending_.entries + at, &entry, sizeof(entry));
    at = 0;
  }

  Header header{};
  header.version = kVersion;
  header.sequence = sequence_++;
  header.length = static_cast<uint32_t>(payload.size());
  header.bodyVersion = kBodyVersion;
  header.category = category;
  header.subject = subject;
  header.tag = tag;
  if (category == kAnswers) {
    header.inlineLength = static_cast<uint32_t>(payload.size() - sizeof(uint32_t));
  }
  auto place = sending_.entries + at;
  std::memcpy(place, &entry, sizeof(entry));
  std::memcpy(place + sizeof(entry), &header, sizeof(header));
  std::memcpy(place + sizeof(entry) + sizeof(header), payload.data(), payload.size());

  auto written = static_cast<uint32_t>((after == sending_.size) ? 0 : after);
  host_.fence();
  std::memcpy(sending_.header + kRingWritten, &written, sizeof(written));
  host_.send(message(kSent, written));
  return true;
}
} // namespace desktop::apple_dcp
