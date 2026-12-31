/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple's coprocessors
 *   Desktop Drivers
 **********************************************************/
#include "coprocessor.h"

#include <base/log.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <chrono>
#include <utility>

namespace desktop::rtkit {
namespace {
constexpr size_t kPageSize = 0x1000;

// The mailbox's registers: whether each direction can take or has a message, and the messages. The
// second half of one sends it, or lets the next be read.
constexpr size_t kSendState = 0x110;
constexpr uint32_t kSendFull = 1u << 16;
constexpr size_t kReceiveState = 0x114;
constexpr uint32_t kReceiveEmpty = 1u << 17;
constexpr size_t kSendData = 0x800;
constexpr size_t kSendEndpoint = 0x808;
constexpr size_t kReceiveData = 0x830;
constexpr size_t kReceiveEndpoint = 0x838;
constexpr size_t kMailboxSize = 0x1000;

// How long a coprocessor may take to wake or to sleep, and how often to look, in microseconds.
constexpr uint64_t kPatience = 1000 * 1000;
constexpr uint64_t kLook = 1000;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

template <typename Value> volatile Value &at(const Registers &registers, size_t offset) {
  return *reinterpret_cast<volatile Value *>(registers.base() + offset);
}
} // namespace

Registers::Registers(base::Pageset pages, uint64_t offset, uint64_t size)
    : pages_(std::move(pages)), size_(static_cast<size_t>(size)) {
  auto extent = (static_cast<size_t>(offset + size) + kPageSize - 1) & ~(kPageSize - 1);
  mapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
  base_ = reinterpret_cast<volatile uint8_t *>(
              mapping_.map(pages_, extent, MemoryPermissions::kReadWrite,
                           MemoryCache::kStrongUncacheable, 0, mapping_.start())) +
          offset;
}

base::Async<Registers> window(rpc::DeviceManager::Client &manager, uint32_t index) {
  auto request = manager.regionRequest();
  request.setIndex(index);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    co_return Registers();
  }
  co_return Registers(base::Pageset(answer.handles.pages.release()), answer.results().getOffset(),
                      answer.results().getSize());
}

base::Async<std::optional<Companion>> companion(rpc::DevicetreeNode::Client &node,
                                                rpc::DeviceManager::Client &manager,
                                                const char *property) {
  auto request = node.companionRequest();
  request.setProperty(property);
  auto found = co_await request.send();
  if (!found.ok()) {
    co_return std::nullopt;
  }

  Companion parts;
  parts.registers = co_await window(manager, found.results().getRegion());
  if (!parts.registers.base()) {
    co_return std::nullopt;
  }
  if (found.results().getHasInterrupt()) {
    auto line = manager.interruptRequest();
    line.setIndex(found.results().getInterrupt());
    auto claimed = co_await line.send();
    if (!claimed.ok()) {
      co_return std::nullopt;
    }
    parts.interrupt = claimed.handles.interrupt.take();
  }
  co_return parts;
}

Coprocessor::Coprocessor(base::Executor &executor, std::string name, Companion mailbox, Host host)
    : executor_(executor), name_(std::move(name)), mailbox_(std::move(mailbox)),
      protocol_(std::move(host)) {}

base::Async<bool> Coprocessor::start() {
  failure_.clear();
  waiting_.clear();
  protocol_.reset();
  if ((mailbox_.registers.size() < kMailboxSize) || !mailbox_.interrupt.valid()) {
    failure_ = "its mailbox is not all there";
    co_return false;
  }
  if (!pumping_) {
    pumping_ = true;
    executor_.spawn(pump());
  }

  push(protocol_.wake());
  if (!co_await until([this] { return protocol_.awake(); }, "wake")) {
    co_return false;
  }
  push(protocol_.join());
  co_return co_await until([this] { return protocol_.joined(); }, "start");
}

base::Async<bool> Coprocessor::stop() {
  if (!failure_.empty()) {
    co_return false;
  }
  push(protocol_.leave());
  if (!co_await until([this] { return protocol_.left(); }, "stop")) {
    co_return false;
  }
  push(protocol_.sleep());
  co_return co_await until([this] { return protocol_.asleep(); }, "sleep");
}

bool Coprocessor::open(uint32_t endpoint, std::function<void(uint64_t)> taker) {
  if (!protocol_.has(endpoint) || (endpoint < kFirstApplicationEndpoint)) {
    return false;
  }
  takers_[endpoint] = std::move(taker);
  push(Protocol::start(endpoint));
  return true;
}

void Coprocessor::send(uint32_t endpoint, uint64_t data) { push({data, endpoint}); }

base::Async<bool> Coprocessor::until(std::function<bool()> reached, const char *what) {
  auto timer = base::Timer::create();
  for (auto deadline = now() + kPatience; !reached();) {
    if (!failure_.empty()) {
      co_return false;
    }
    if (now() >= deadline) {
      failure_ = std::string("it did not ") + what;
      co_return false;
    }
    timer.setAfter(std::chrono::microseconds(kLook));
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  co_return true;
}

base::Task Coprocessor::pump() {
  for (;;) {
    auto status = co_await base::Awaitable(executor_, mailbox_.interrupt);
    if (status != SystemCallError::kSuccess) {
      base::logError("Waiting for the mailbox of %s failed with %ld.", name_.c_str(),
                     static_cast<long>(status));
      co_return;
    }

    // The line stays raised while there is a message to read, so everything is read before it is
    // unmasked. A message that arrives in between raises it again.
    receive();
    mailbox_.interrupt.acknowledge();
  }
}

void Coprocessor::receive() {
  while (!(at<uint32_t>(mailbox_.registers, kReceiveState) & kReceiveEmpty)) {
    Message message;
    message.data = at<uint64_t>(mailbox_.registers, kReceiveData);
    message.endpoint =
        static_cast<uint32_t>(at<uint64_t>(mailbox_.registers, kReceiveEndpoint) & 0xff);
    // What it wrote before it said so.
    base::deviceFence();

    if (message.endpoint >= kFirstApplicationEndpoint) {
      if (auto taker = takers_.find(message.endpoint); taker != takers_.end()) {
        taker->second(message.data);
      }
      continue;
    }
    for (const auto &answer : protocol_.take(message)) {
      push(answer);
    }
    check();
  }
}

// Reports what went wrong, the first time something has.
void Coprocessor::check() {
  if (protocol_.failure().empty() || !failure_.empty()) {
    return;
  }
  failure_ = protocol_.failure();
  base::logError("The coprocessor of %s cannot be used: %s.", name_.c_str(), failure_.c_str());
  for (const auto &line : protocol_.report()) {
    base::logError("  %s", line.c_str());
  }
  if (failed_) {
    failed_();
  }
}

void Coprocessor::push(const Message &message) {
  waiting_.push_back(message);
  if (!flush() && !retrying_) {
    retrying_ = true;
    executor_.spawn(retry());
  }
}

// Sends what is waiting, in order, and returns whether there was room for all of it.
bool Coprocessor::flush() {
  while (!waiting_.empty()) {
    if (at<uint32_t>(mailbox_.registers, kSendState) & kSendFull) {
      return false;
    }
    // After whatever was written to memory for it.
    base::deviceFence();
    at<uint64_t>(mailbox_.registers, kSendData) = waiting_.front().data;
    at<uint64_t>(mailbox_.registers, kSendEndpoint) = waiting_.front().endpoint;
    waiting_.pop_front();
  }
  return true;
}

base::Task Coprocessor::retry() {
  auto timer = base::Timer::create();
  while (!flush() && failure_.empty()) {
    timer.setAfter(std::chrono::microseconds(kLook));
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  retrying_ = false;
}
} // namespace desktop::rtkit
