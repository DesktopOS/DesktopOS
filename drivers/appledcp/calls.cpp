/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Calls between a Mac's display coprocessor and its driver
 *   Desktop Drivers
 **********************************************************/
#include "calls.h"

#include <cstring>
#include <utility>

namespace desktop::apple_dcp {
namespace {
// A message's kind, and for the one about the shared memory its address, above the rest.
constexpr uint64_t kKindMask = 0xf;
constexpr uint64_t kIntroduce = 0;
constexpr uint64_t kReady = 1;
constexpr uint64_t kCall = 2;
constexpr uint64_t kIntroduced = 4u << 4;
constexpr unsigned kAddressShift = 16;

// A call's message: whether it is a return, which context it is in, and where the call is in that
// context's part of the memory.
constexpr uint64_t kReturn = 1u << 6;
constexpr unsigned kContextShift = 8;
constexpr unsigned kOffsetShift = 16;
constexpr unsigned kLengthShift = 32;

// The contexts: a call made by the driver, one made by the coprocessor while that is running, and
// one it makes of itself. The second three are the same again, for calls that do not wait for those
// of the first. The driver uses only the first.
constexpr unsigned kCallback = 0;
constexpr unsigned kCommand = 2;
constexpr unsigned kNotice = 3;
constexpr unsigned kOtherCallback = 4;
constexpr unsigned kOtherNotice = 7;

// Where each context's calls from the coprocessor are. Those from the driver are at the start.
constexpr size_t kNoPart = ~size_t{0};
constexpr size_t partOf(unsigned context) {
  switch (context) {
  case kNotice:
    return 0x40000;
  case kOtherNotice:
    return 0x48000;
  case kCallback:
    return 0x60000;
  case kOtherCallback:
    return 0x68000;
  default:
    return kNoPart;
  }
}
constexpr size_t kPartSize = 0x8000;

// A call's header: the function's name, backward, and how long its input and output are, which
// follow.
struct Header {
  char name[4];
  uint32_t inputSize;
  uint32_t outputSize;
};
static_assert(sizeof(Header) == 12);

constexpr size_t kAlignment = 0x40;
constexpr size_t aligned(size_t size) { return (size + kAlignment - 1) & ~(kAlignment - 1); }

// More calls within calls than either ever makes.
constexpr size_t kDeepest = 8;
} // namespace

uint64_t Calls::introduce(uint64_t address) {
  return (address << kAddressShift) | kIntroduced | kIntroduce;
}

bool Calls::take(uint64_t message) {
  auto kind = message & kKindMask;
  if (kind == kReady) {
    ready_ = true;
    return true;
  }
  if (kind != kCall) {
    return fail("a message of no known kind");
  }
  auto context = static_cast<unsigned>((message >> kContextShift) & 0xf);
  if (context >= kContexts) {
    return fail("a call in no known context");
  }
  return (message & kReturn) ? takeReturn(context)
                             : takeCall(context, (message >> kOffsetShift) & 0xffff,
                                        static_cast<uint32_t>(message >> kLengthShift));
}

bool Calls::fail(const char *why) {
  failure_ = why;
  return false;
}

bool Calls::takeCall(unsigned context, size_t offset, size_t length) {
  auto part = partOf(context);
  Header header;
  if ((part == kNoPart) || (length < sizeof(header)) || (offset > kPartSize) ||
      (length > kPartSize - offset)) {
    return fail("a call that is not where calls are");
  }
  auto &stack = stacks_[context];
  if (stack.size() == kDeepest) {
    return fail("too many calls within calls");
  }

  auto *at = shared_ + part + offset;
  std::memcpy(&header, at, sizeof(header));
  auto room = length - sizeof(header);
  if ((header.inputSize > room) || (header.outputSize > room - header.inputSize)) {
    return fail("a call longer than it says");
  }
  unsigned number = 0;
  for (unsigned digit = 3; digit-- > 0;) {
    if ((header.name[digit] < '0') || (header.name[digit] > '9')) {
      return fail("a call of no function");
    }
    number = number * 10 + static_cast<unsigned>(header.name[digit] - '0');
  }
  if (header.name[3] != 'D') {
    return fail("a call of no function");
  }

  auto *input = at + sizeof(header);
  auto *output = input + header.inputSize;
  std::memset(output, 0, header.outputSize);
  stack.push_back({output, header.outputSize, offset + aligned(length), false, nullptr});
  if (handler_(number, {input, header.inputSize}, {output, header.outputSize})) {
    stack.pop_back();
    send_(kCall | kReturn | (uint64_t{context} << kContextShift));
  }
  return true;
}

bool Calls::takeReturn(unsigned context) {
  auto &stack = stacks_[context];
  if (stack.empty() || !stack.back().ours) {
    return fail("a return from nothing");
  }
  auto frame = std::move(stack.back());
  stack.pop_back();
  std::vector<uint8_t> output(frame.output, frame.output + frame.outputSize);
  if (frame.done) {
    frame.done(true, output);
  }
  next();
  return true;
}

void Calls::answered() {
  auto &stack = stacks_[kCallback];
  if (stack.empty() || stack.back().ours) {
    return;
  }
  stack.pop_back();
  send_(kCall | kReturn | (uint64_t{kCallback} << kContextShift));
}

void Calls::call(const char *name, std::vector<uint8_t> input, size_t outputSize, Done done) {
  waiting_.push_back({name, std::move(input), outputSize, std::move(done)});
  next();
}

void Calls::callWhileAnswering(const char *name, std::vector<uint8_t> input, size_t outputSize,
                               Done done) {
  begin(kCallback, {name, std::move(input), outputSize, std::move(done)});
}

void Calls::next() {
  if (!waiting_.empty() && stacks_[kCommand].empty()) {
    auto call = std::move(waiting_.front());
    waiting_.pop_front();
    begin(kCommand, std::move(call));
  }
}

void Calls::begin(unsigned context, Waiting call) {
  auto &stack = stacks_[context];
  auto offset = stack.empty() ? size_t{0} : stack.back().end;
  auto length = sizeof(Header) + call.input.size() + call.outputSize;
  if ((call.name.size() != 4) || (offset > kPartSize) || (length > kPartSize - offset)) {
    if (call.done) {
      call.done(false, {});
    }
    return;
  }

  Header header{{call.name[3], call.name[2], call.name[1], call.name[0]},
                static_cast<uint32_t>(call.input.size()),
                static_cast<uint32_t>(call.outputSize)};
  auto *at = shared_ + offset;
  std::memcpy(at, &header, sizeof(header));
  if (!call.input.empty()) {
    std::memcpy(at + sizeof(header), call.input.data(), call.input.size());
  }
  auto *output = at + sizeof(header) + call.input.size();
  std::memset(output, 0, call.outputSize);
  stack.push_back({output, call.outputSize, offset + aligned(length), true, std::move(call.done)});
  send_(kCall | (uint64_t{context} << kContextShift) | (uint64_t{offset} << kOffsetShift) |
        (uint64_t{length} << kLengthShift));
}

void Calls::abandon() {
  std::vector<Done> told;
  for (auto &stack : stacks_) {
    for (auto &frame : stack) {
      told.push_back(std::move(frame.done));
    }
    stack.clear();
  }
  for (auto &call : waiting_) {
    told.push_back(std::move(call.done));
  }
  waiting_.clear();
  for (const auto &done : told) {
    if (done) {
      done(false, {});
    }
  }
}
} // namespace desktop::apple_dcp
