/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What Apple's coprocessors say
 *   Desktop Drivers
 **********************************************************/
#include "protocol.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace desktop::rtkit {
namespace {
constexpr size_t kPageSize = 0x1000;

// The endpoints every coprocessor has some of.
constexpr uint32_t kManagement = 0;
constexpr uint32_t kCrashReport = 1;
constexpr uint32_t kSystemLog = 2;
constexpr uint32_t kDebug = 3;
constexpr uint32_t kReports = 4;
constexpr uint32_t kLog = 8;
constexpr uint32_t kStarted[] = {kCrashReport, kSystemLog, kDebug, kReports, kLog};

// The kind of a message, in every endpoint's but kLog's.
constexpr unsigned kKindShift = 52;

constexpr uint32_t kindOf(uint64_t data) { return (data >> kKindShift) & 0xff; }
constexpr uint64_t ofKind(uint32_t kind) { return uint64_t{kind} << kKindShift; }

// kManagement's. A hello carries the oldest and newest version the coprocessor speaks, and its
// answer the one chosen, twice.
constexpr uint32_t kHello = 1;
constexpr uint32_t kHelloAnswer = 2;
constexpr uint32_t kStartEndpoint = 5;
constexpr uint32_t kCoprocessorPower = 6;
constexpr uint32_t kCoprocessorPowerIs = 7;
constexpr uint32_t kEndpoints = 8;
constexpr uint32_t kProcessorPower = 11;

constexpr uint32_t kOldestVersion = 11;
constexpr uint32_t kNewestVersion = 12;

// The endpoints come 32 at a time, as bits, with which 32 they are and whether they are the last.
constexpr unsigned kEndpointGroupShift = 32;
constexpr uint64_t kEndpointGroupMask = 7;
constexpr uint64_t kLastEndpoints = uint64_t{1} << 51;
constexpr uint64_t kMoreEndpoints = 1;
constexpr unsigned kStartedEndpointShift = 32;
constexpr uint64_t kStart = 1u << 1;

// A power state is 16 bits, of which the low byte is what a state is reported as. Waking asks for
// more than to be on: it also starts what a coprocessor asleep has stopped.
constexpr uint64_t kStateMask = 0xff;
constexpr uint64_t kWake = 0x220;

// A request for memory, and its answer, in the three endpoints that write to it: how many pages,
// and the address, which is the coprocessor's own memory where it is not zero in the request.
constexpr uint32_t kBuffer = 1;
constexpr unsigned kBufferPagesShift = 44;
constexpr uint64_t kBufferPagesMask = 0xff;
constexpr uint64_t kBufferAddressMask = (uint64_t{1} << kBufferPagesShift) - 1;

// kSystemLog's: the layout of its memory, and an entry written there, which waits to be answered.
constexpr uint32_t kSystemLogEntry = 5;
constexpr uint32_t kSystemLogLayout = 8;
constexpr size_t kEntryHeader = 32;
constexpr size_t kEntrySource = 8;
constexpr size_t kEntrySourceSize = 24;

// kReports' two that wait to be answered. What they say is not known.
constexpr uint32_t kReportsFirst = 8;
constexpr uint32_t kReportsSecond = 12;

// kLog's, whose kinds are elsewhere and whose memory is measured in bytes and placed in pages.
constexpr unsigned kLogKindShift = 56;
constexpr uint32_t kLogBuffer = 1;
constexpr unsigned kLogSizeShift = 36;
constexpr uint64_t kLogSizeMask = 0xfffff;
constexpr uint64_t kLogPageMask = (uint64_t{1} << kLogSizeShift) - 1;

// A crash report: a header, then sections, each with a header of its own that says what it is and
// its whole size.
constexpr uint32_t kReportHeader = 32;
constexpr uint32_t kSectionHeader = 16;
constexpr size_t kReportLines = 32;

constexpr uint32_t named(const char (&name)[5]) {
  return (uint32_t{static_cast<uint8_t>(name[0])} << 24) |
         (uint32_t{static_cast<uint8_t>(name[1])} << 16) |
         (uint32_t{static_cast<uint8_t>(name[2])} << 8) | static_cast<uint8_t>(name[3]);
}
} // namespace

void Protocol::reset() {
  coprocessor_ = Power::kAsleep;
  processor_ = Power::kQuiet;
  endpoints_.clear();
  buffers_.clear();
  logEntries_ = 0;
  logText_ = 0;
  failure_.clear();
  report_.clear();
}

Message Protocol::wake() const { return {ofKind(kCoprocessorPower) | kWake, kManagement}; }

Message Protocol::join() const {
  return {ofKind(kProcessorPower) | static_cast<uint64_t>(Power::kOn), kManagement};
}

Message Protocol::leave() const {
  return {ofKind(kProcessorPower) | static_cast<uint64_t>(Power::kQuiet), kManagement};
}

Message Protocol::sleep() const {
  return {ofKind(kCoprocessorPower) | static_cast<uint64_t>(Power::kAsleep), kManagement};
}

Message Protocol::start(uint32_t endpoint) {
  return {ofKind(kStartEndpoint) | (uint64_t{endpoint} << kStartedEndpointShift) | kStart,
          kManagement};
}

bool Protocol::has(uint32_t endpoint) const {
  return std::find(endpoints_.begin(), endpoints_.end(), endpoint) != endpoints_.end();
}

void Protocol::fail(std::string why) {
  if (failure_.empty()) {
    failure_ = std::move(why);
  }
}

std::vector<Message> Protocol::take(const Message &message) {
  switch (message.endpoint) {
  case kManagement:
    return takeManagement(message.data);
  case kCrashReport:
    // It asks for memory once, as it wakes. A second time is to say it has written there.
    if (auto buffer = buffers_.find(kCrashReport); buffer != buffers_.end()) {
      fail("it crashed");
      if (auto *report = host_.find(buffer->second.address, buffer->second.size)) {
        readReport(report, buffer->second.size);
      }
      return {};
    }
    return takeBuffer(message.endpoint, message.data);
  case kSystemLog:
    return takeSystemLog(message.data);
  case kReports:
    if ((kindOf(message.data) == kReportsFirst) || (kindOf(message.data) == kReportsSecond)) {
      return {message};
    }
    return takeBuffer(message.endpoint, message.data);
  case kLog:
    return takeLog(message.data);
  default:
    return {};
  }
}

std::vector<Message> Protocol::takeManagement(uint64_t data) {
  switch (kindOf(data)) {
  case kHello: {
    auto oldest = static_cast<uint32_t>(data & 0xffff);
    auto newest = static_cast<uint32_t>((data >> 16) & 0xffff);
    if ((oldest > kNewestVersion) || (newest < kOldestVersion)) {
      fail("it speaks versions " + std::to_string(oldest) + " to " + std::to_string(newest) +
           " of the protocol");
      return {};
    }
    auto version = uint64_t{std::min(newest, kNewestVersion)};
    return {{ofKind(kHelloAnswer) | (version << 16) | version, kManagement}};
  }

  case kEndpoints: {
    auto group = static_cast<uint32_t>((data >> kEndpointGroupShift) & kEndpointGroupMask);
    for (uint32_t bit = 0; bit < 32; ++bit) {
      if ((data & (uint64_t{1} << bit)) && !has(group * 32 + bit)) {
        endpoints_.push_back(group * 32 + bit);
      }
    }

    auto last = (data & kLastEndpoints) != 0;
    std::vector<Message> answers{{ofKind(kEndpoints) | (uint64_t{group} << kEndpointGroupShift) |
                                      (last ? kLastEndpoints : kMoreEndpoints),
                                  kManagement}};
    if (last) {
      for (auto endpoint : kStarted) {
        if (has(endpoint)) {
          answers.push_back(start(endpoint));
        }
      }
    }
    return answers;
  }

  case kCoprocessorPowerIs:
    coprocessor_ = static_cast<Power>(data & kStateMask);
    return {};
  case kProcessorPower:
    processor_ = static_cast<Power>(data & kStateMask);
    return {};
  default:
    return {};
  }
}

std::vector<Message> Protocol::takeBuffer(uint32_t endpoint, uint64_t data) {
  if (kindOf(data) != kBuffer) {
    return {};
  }

  auto pages = (data >> kBufferPagesShift) & kBufferPagesMask;
  auto address = data & kBufferAddressMask;
  auto size = static_cast<size_t>(pages) * kPageSize;
  if (address) {
    buffers_[endpoint] = {address, size};
    return {};
  }

  auto given = host_.allocate(size);
  if (!given || (*given & ~kBufferAddressMask)) {
    fail("there is no memory for its logs");
    return {};
  }
  buffers_[endpoint] = {*given, size};
  return {{ofKind(kBuffer) | (pages << kBufferPagesShift) | *given, endpoint}};
}

std::vector<Message> Protocol::takeSystemLog(uint64_t data) {
  switch (kindOf(data)) {
  case kSystemLogLayout:
    logEntries_ = data & 0xff;
    logText_ = (data >> 24) & 0xff;
    return {};

  case kSystemLogEntry: {
    auto entry = static_cast<uint32_t>(data & 0xff);
    auto size = kEntryHeader + logText_;
    auto buffer = buffers_.find(kSystemLog);
    if ((entry < logEntries_) && (buffer != buffers_.end()) &&
        ((entry + 1) * size <= buffer->second.size)) {
      if (auto *at = host_.find(buffer->second.address + entry * size, size)) {
        host_.log(text(at + kEntrySource, kEntrySourceSize) + ": " +
                  text(at + kEntryHeader, logText_));
      }
    }
    return {{data, kSystemLog}};
  }

  default:
    return takeBuffer(kSystemLog, data);
  }
}

std::vector<Message> Protocol::takeLog(uint64_t data) {
  if ((data >> kLogKindShift) != kLogBuffer) {
    return {};
  }

  auto size = (data >> kLogSizeShift) & kLogSizeMask;
  auto address = (data & kLogPageMask) * kPageSize;
  if (address) {
    return {};
  }

  auto given = host_.allocate(static_cast<size_t>(size));
  if (!given || (*given / kPageSize > kLogPageMask)) {
    fail("there is no memory for its logs");
    return {};
  }
  return {{(uint64_t{kLogBuffer} << kLogKindShift) | (size << kLogSizeShift) | (*given / kPageSize),
           kLog}};
}

// The printable part of text that may not end, without the spaces after it.
std::string Protocol::text(const volatile uint8_t *from, size_t most) const {
  std::string found;
  for (size_t i = 0; (i < most) && from[i]; ++i) {
    auto character = static_cast<char>(from[i]);
    found.push_back(((character >= ' ') && (character <= '~')) ? character : ' ');
  }
  while (!found.empty() && (found.back() == ' ')) {
    found.pop_back();
  }
  return found;
}

// Keeps what the report says in words: its messages, and the version of the coprocessor's software.
void Protocol::readReport(const volatile uint8_t *report, size_t size) {
  auto word = [&](size_t at) {
    uint32_t value = 0;
    for (unsigned byte = 0; byte < sizeof(value); ++byte) {
      value |= uint32_t{report[at + byte]} << (8 * byte);
    }
    return value;
  };
  if ((size < kReportHeader) || (word(0) != named("CLHE"))) {
    return;
  }

  auto end = std::min<size_t>(word(8), size);
  for (size_t at = kReportHeader; at + kSectionHeader <= end;) {
    auto name = word(at);
    auto length = size_t{word(at + 12)};
    if ((length < kSectionHeader) || (length > end - at)) {
      return;
    }

    // Messages follow a number, and the version follows an identifier.
    auto skipped = (name == named("Cstr")) ? size_t{4} : size_t{16};
    if ((name == named("Cstr")) || (name == named("Cver"))) {
      auto from = at + kSectionHeader + skipped;
      while ((from < at + length) && (report_.size() < kReportLines)) {
        size_t line = 0;
        while ((from + line < at + length) && report[from + line] &&
               (report[from + line] != '\n')) {
          ++line;
        }
        if (auto words = text(report + from, line); !words.empty()) {
          report_.push_back(std::move(words));
        }
        if ((from + line >= at + length) || !report[from + line]) {
          break;
        }
        from += line + 1;
      }
    }
    at += length;
  }
}
} // namespace desktop::rtkit
