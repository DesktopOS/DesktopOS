/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A device that plays, as its driver serves it
 *   Desktop Drivers
 **********************************************************/
#include "output.h"

#include <algorithm>
#include <atomic>
#include <base/error.h>
#include <base/log.h>
#include <base/rpc/server.h>
#include <cstring>
#include <exception>
#include <utility>

namespace desktop::audio_output {

// A caller's connection.
class OutputDevice::Connection : public rpc::AudioOutput::Service {
public:
  Connection(OutputDevice &device, base::Channel client)
      : device_(device), server_(device.executor_, std::move(client), *this) {
    server_.onEnded([](void *self) { static_cast<Connection *>(self)->closed(); }, this);
    server_.start();
  }

  // Whether it has gone, with no call still being answered and its session stopped.
  bool finished() const { return left_ && server_.finished() && server_.idle(); }
  bool isClosed() const { return closed_; }

  base::rpc::Handled info(InfoContext context) override {
    if (device_.dead_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    const auto &limits = device_.limits_;
    auto rates = context.results().initSampleRates(static_cast<unsigned>(limits.rates.size()));
    for (unsigned index = 0; index < rates.size(); ++index) {
      rates.set(index, limits.rates[index]);
    }
    context.results().setPeriodFrames(1);
    context.results().setBufferFrames(kPeriodFrames);
    context.results().setBuffers(kPeriods);
    context.reply();
    co_return;
  }

  base::rpc::Handled configure(ConfigureContext context) override {
    auto params = context.params();
    std::string output = params.getOutput().cStr();
    auto status = co_await device_.configure(*this, output, params.getSampleRate());
    if (status == SystemCallError::kSuccess) {
      try {
        context.handles.pages = device_.pages_.duplicate(
            PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kObserve |
            PagesetRights::kRead | PagesetRights::kWrite);
      } catch (const std::exception &thrown) {
        status = base::errorOf(thrown);
      }
      if (status != SystemCallError::kSuccess) {
        (void)co_await device_.stop(*this);
      }
    }
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    auto reserve = static_cast<uint64_t>(device_.limits_.reserve.count());
    context.results().setReserveFrames(
        static_cast<uint32_t>((reserve * params.getSampleRate() + 999'999) / 1'000'000));
    if (context.reply() != SystemCallError::kSuccess) {
      (void)co_await device_.stop(*this);
    }
  }

  base::rpc::Handled acquire(AcquireContext context) override {
    if (auto status = held(); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    auto free = std::ranges::find_if(
        device_.periods_, [](const Period &period) { return !period.busy && !period.leased; });
    if (free == device_.periods_.end()) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    free->leased = true;
    free->lease = ++device_.nextLease_;
    auto index = static_cast<uint32_t>(free - device_.periods_.begin());
    context.results().setBuffer(index);
    context.results().setLease(free->lease);
    context.results().setOffset(uint64_t{index} * kPlaceBytes);
    context.results().setCapacityFrames(kPeriodFrames);
    if (context.reply() != SystemCallError::kSuccess) {
      free->leased = false;
    }
  }

  base::rpc::Handled discard(DiscardContext context) override {
    auto status = held();
    if (status == SystemCallError::kSuccess) {
      auto *period = leased(context.params().getBuffer(), context.params().getLease());
      if (period) {
        period->leased = false;
        context.reply();
        co_return;
      }
      status = SystemCallError::kInvalid;
    }
    context.fail(status);
  }

  // Once identified, a submission consumes its lease whatever becomes of it.
  base::rpc::Handled submit(SubmitContext context) override {
    if (auto status = held(); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    auto index = context.params().getBuffer();
    auto *period = leased(index, context.params().getLease());
    if (period) {
      period->leased = false;
    }
    auto frames = context.params().getFrames();
    if (!period || !frames || (frames > kPeriodFrames)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    period->busy = true;
    period->done = period->canceled = false;
    device_.submitted_ += frames;
    period->end = device_.submitted_;
    period->frames = frames;
    period->late = std::exchange(device_.silence_, 0);
    device_.queue_.push_back(index);
    if (device_.running_) {
      device_.player_.submitted();
    }
    while (!period->done && !period->canceled) {
      co_await device_.changed_;
    }
    period->busy = false;
    if (period->canceled) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    context.results().setLatencyFrames(static_cast<uint32_t>(device_.submitted_ - device_.played_));
    context.results().setLateFrames(period->late);
    context.reply();
  }

  base::rpc::Handled start(StartContext context) override {
    auto status = co_await device_.start(*this);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled stop(StopContext context) override {
    auto status = co_await device_.stop(*this);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
  }

  base::rpc::Handled outputs(OutputsContext context) override {
    auto since = context.params().getSince();
    if (since == device_.generation_) {
      if (listing_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
      listing_ = true;
      while (!closed_ && !device_.dead_ && (since == device_.generation_)) {
        co_await device_.changed_;
      }
      listing_ = false;
    }
    if (closed_ || device_.dead_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto list = context.results().initOutputs(static_cast<unsigned>(device_.outputs_.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      const auto &output = device_.outputs_[index];
      list[index].setIdentifier(output.identifier.c_str());
      list[index].setName(output.name.c_str());
      list[index].setIdentity(output.identity.c_str());
      list[index].setKind(output.kind);
    }
    context.results().setGeneration(device_.generation_);
    context.reply();
  }

private:
  // Whether this connection holds the session.
  SystemCallError held() const {
    return (closed_ || device_.dead_)                          ? SystemCallError::kCanceled
           : ((device_.owner_ != this) || !device_.accepting_) ? SystemCallError::kNotReady
                                                               : SystemCallError::kSuccess;
  }

  Period *leased(uint32_t index, uint64_t lease) {
    auto known = (index < kPeriods) && device_.periods_[index].leased &&
                 (device_.periods_[index].lease == lease);
    return known ? &device_.periods_[index] : nullptr;
  }

  void closed() {
    closed_ = true;
    device_.changed_.notify();
    device_.executor_.spawn(close());
  }
  base::Task close() {
    (void)co_await device_.stop(*this);
    left_ = true;
  }

  OutputDevice &device_;
  bool listing_ = false, closed_ = false, left_ = false;
  rpc::AudioOutput::Server server_;
};

OutputDevice::OutputDevice(base::Executor &executor, Player &player)
    : executor_(executor), player_(player), changed_(executor), changes_(executor) {}
OutputDevice::~OutputDevice() = default;

void OutputDevice::publish(std::vector<Output> outputs) {
  if (outputs == outputs_) {
    return;
  }
  outputs_ = std::move(outputs);
  // Zero reads now, so the generation never takes it.
  if (!++generation_) {
    ++generation_;
  }
  changed_.notify();
}

void OutputDevice::connect(base::Channel client) {
  std::erase_if(connections_, [](const auto &connection) { return connection->finished(); });
  connections_.push_back(std::make_unique<Connection>(*this, std::move(client)));
}

base::Async<SystemCallError> OutputDevice::configure(Connection &connection,
                                                     const std::string &output, uint32_t rate) {
  auto held = co_await changes_.lock();
  if (dead_ || connection.isClosed()) {
    co_return SystemCallError::kCanceled;
  }
  if (owner_ || std::ranges::any_of(periods_, &Period::busy)) {
    co_return SystemCallError::kNotReady;
  }
  auto listed = std::ranges::find_if(
      outputs_, [&](const Output &each) { return output.empty() || (output == each.identifier); });
  if (listed == outputs_.end()) {
    co_return SystemCallError::kNotFound;
  }
  if (std::ranges::find(limits_.rates, rate) == limits_.rates.end()) {
    co_return SystemCallError::kInvalid;
  }
  auto chosen = listed->identifier;

  constexpr size_t kPoolBytes = size_t{kPeriods} * kPlaceBytes;
  try {
    pages_ = base::Pageset::create(kPoolBytes, kPagesetRevocable);
    pages_.alloc(0, kPoolBytes);
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, kPoolBytes);
    memory_ = reinterpret_cast<const uint8_t *>(
        mapping_.map(pages_, kPoolBytes, MemoryPermissions::kRead));
  } catch (const std::exception &thrown) {
    base::logError("No memory to play from: %s.", thrown.what());
    retire();
    co_return base::errorOf(thrown);
  }
  submitted_ = taken_ = played_ = 0;
  silence_ = 0;
  owner_ = &connection;
  auto status = co_await player_.preparePlayback(chosen, rate);
  if (dead_) {
    status = SystemCallError::kCanceled;
  }
  if (status != SystemCallError::kSuccess) {
    retire();
    co_return status;
  }
  accepting_ = true;
  co_return status;
}

base::Async<SystemCallError> OutputDevice::start(Connection &connection) {
  auto held = co_await changes_.lock();
  if (dead_ || connection.isClosed()) {
    co_return SystemCallError::kCanceled;
  }
  if ((owner_ != &connection) || running_) {
    co_return SystemCallError::kNotReady;
  }
  auto status = co_await player_.startPlayback();
  if (dead_) {
    status = SystemCallError::kCanceled;
  }
  running_ = status == SystemCallError::kSuccess;
  if (running_) {
    // What was submitted as it started.
    player_.submitted();
  }
  co_return status;
}

base::Async<SystemCallError> OutputDevice::stop(Connection &connection) {
  auto held = co_await changes_.lock();
  if (owner_ != &connection) {
    co_return dead_ ? SystemCallError::kCanceled : SystemCallError::kNotReady;
  }
  accepting_ = running_ = false;
  if (!dead_) {
    (void)co_await player_.stopPlayback();
  }
  retire();
  co_return dead_ ? SystemCallError::kCanceled : SystemCallError::kSuccess;
}

// The caller's handles and mappings stop working before the memory is let go, so they cannot reach
// a later session's.
void OutputDevice::retire() {
  accepting_ = running_ = false;
  for (auto &period : periods_) {
    period.leased = false;
    period.canceled = period.busy && !period.done;
  }
  queue_.clear();
  taken_ = played_ = submitted_;
  if (pages_.valid()) {
    pages_.revoke();
  }
  memory_ = nullptr;
  mapping_ = {};
  pages_ = {};
  owner_ = nullptr;
  changed_.notify();
}

uint32_t OutputDevice::take(int16_t *into, uint32_t frames) {
  uint32_t copied = 0;
  while (memory_ && (copied < frames) && !queue_.empty()) {
    auto index = queue_.front();
    auto left = static_cast<uint32_t>(periods_[index].end - taken_);
    auto count = std::min(left, frames - copied);
    // Pairs with the fence a producer publishes its samples with.
    std::atomic_thread_fence(std::memory_order_acquire);
    memcpy(into + size_t{copied} * 2,
           memory_ + size_t{index} * kPlaceBytes +
               size_t{periods_[index].frames - left} * kFrameBytes,
           size_t{count} * kFrameBytes);
    copied += count;
    taken_ += count;
    if (count == left) {
      queue_.pop_front();
    }
  }
  memset(into + size_t{copied} * 2, 0, size_t{frames - copied} * kFrameBytes);
  // Silence before a session's first frame keeps nothing waiting.
  silence_ += submitted_ ? frames - copied : 0;
  return copied;
}

void OutputDevice::played(uint32_t frames) {
  played_ = std::min(played_ + frames, taken_);
  auto completed = false;
  for (auto &period : periods_) {
    if (period.busy && !period.done && !period.canceled && (period.end <= played_)) {
      period.done = completed = true;
    }
  }
  if (completed) {
    changed_.notify();
  }
}

// A session being configured or stopped finds its memory gone, and answers that it was canceled.
void OutputDevice::shutdown() {
  dead_ = true;
  retire();
}
} // namespace desktop::audio_output
