/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A device that records, as its driver serves it
 *   Desktop Drivers
 **********************************************************/
#include "input.h"

#include <algorithm>
#include <atomic>
#include <base/error.h>
#include <base/log.h>
#include <base/rpc/server.h>
#include <cstring>
#include <exception>
#include <utility>

namespace desktop::audio_input {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr size_t wholePages(size_t bytes) { return (bytes + kPageSize - 1) & ~(kPageSize - 1); }
} // namespace

// A caller's connection.
class InputDevice::Connection : public rpc::AudioInput::Service {
public:
  Connection(InputDevice &device, base::Channel client)
      : device_(device), server_(device.executor_, std::move(client), *this) {
    server_.onEnded([](void *self) { static_cast<Connection *>(self)->closed(); }, this);
    server_.start();
  }

  // Whether it has gone, with no call still being answered and its recording stopped.
  bool finished() const { return left_ && server_.finished() && server_.idle(); }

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
    context.results().setMinPeriodFrames(limits.minFrames);
    context.results().setMaxPeriodFrames(limits.maxFrames);
    context.reply();
    co_return;
  }

  base::rpc::Handled inputs(InputsContext context) override {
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
    auto list = context.results().initInputs(static_cast<unsigned>(device_.inputs_.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      const auto &input = device_.inputs_[index];
      list[index].setIdentifier(input.identifier.c_str());
      list[index].setName(input.name.c_str());
      list[index].setIdentity(input.identity.c_str());
      list[index].setKind(input.kind);
    }
    context.results().setGeneration(device_.generation_);
    context.reply();
  }

  base::rpc::Handled start(StartContext context) override {
    auto params = context.params();
    std::string input = params.getInput().cStr();
    auto status =
        co_await device_.start(*this, input, params.getSampleRate(), params.getPeriodFrames());
    if (status == SystemCallError::kSuccess) {
      try {
        context.handles.pages = device_.pages_.duplicate(
            PagesetRights::kRead | PagesetRights::kDuplicate | PagesetRights::kTransfer);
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
    context.results().setPlaceSize(device_.frames_ * kFrameBytes);
    context.results().setPlaces(kPlaces);
    context.reply();
  }

  base::rpc::Handled next(NextContext context) override {
    if (device_.owner_ != this) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (waiting_) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    device_.periods_.giveBack();
    waiting_ = true;
    auto session = sessions_;
    while ((session == sessions_) && !device_.dead_ && !device_.periods_.waiting() &&
           (device_.over_ == SystemCallError::kSuccess)) {
      co_await device_.changed_;
    }
    waiting_ = false;
    if ((session != sessions_) || device_.dead_) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (!device_.periods_.waiting()) {
      context.fail(device_.over_);
      co_return;
    }
    auto period = device_.periods_.take();
    context.results().setPlace(period.place);
    context.results().setFrames(device_.frames_);
    context.results().setTime(period.time);
    context.results().setPosition(period.position);
    context.reply();
  }

  base::rpc::Handled stop(StopContext context) override {
    if (!co_await device_.stop(*this)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    context.reply();
  }

  bool isClosed() const { return closed_; }
  void end() { server_.close(); }
  // The session this has is over, which ends a wait for its next period.
  void leave() { ++sessions_; }

private:
  void closed() {
    closed_ = true;
    device_.changed_.notify();
    device_.executor_.spawn(close());
  }
  base::Task close() {
    (void)co_await device_.stop(*this);
    left_ = true;
  }

  InputDevice &device_;
  uint64_t sessions_ = 0;
  bool listing_ = false, waiting_ = false, closed_ = false, left_ = false;
  rpc::AudioInput::Server server_;
};

InputDevice::InputDevice(base::Executor &executor, Recorder &recorder)
    : executor_(executor), recorder_(recorder), changed_(executor), changes_(executor) {}
InputDevice::~InputDevice() = default;

void InputDevice::publish(std::vector<Input> inputs) {
  if (inputs == inputs_) {
    return;
  }
  inputs_ = std::move(inputs);
  // Zero reads now, so the generation never takes it.
  if (!++generation_) {
    ++generation_;
  }
  changed_.notify();
}

void InputDevice::connect(base::Channel client) {
  std::erase_if(connections_, [](const auto &connection) { return connection->finished(); });
  connections_.push_back(std::make_unique<Connection>(*this, std::move(client)));
}

base::Async<SystemCallError> InputDevice::start(Connection &connection, const std::string &input,
                                                uint32_t rate, uint32_t frames) {
  auto held = co_await changes_.lock();
  if (dead_ || connection.isClosed()) {
    co_return SystemCallError::kCanceled;
  }
  if (owner_) {
    co_return (owner_ == &connection) ? SystemCallError::kInvalid : SystemCallError::kBusy;
  }
  if ((frames < limits_.minFrames) || (frames > limits_.maxFrames) ||
      (std::ranges::find(limits_.rates, rate) == limits_.rates.end())) {
    co_return SystemCallError::kInvalid;
  }
  auto listed = std::ranges::find_if(
      inputs_, [&](const Input &each) { return input.empty() || (input == each.identifier); });
  if (listed == inputs_.end()) {
    co_return SystemCallError::kNotFound;
  }
  auto chosen = listed->identifier;

  try {
    auto size = wholePages(size_t{frames} * kFrameBytes * kPlaces);
    pages_ = base::Pageset::create(size);
    pages_.alloc(0, size);
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
    memory_ =
        reinterpret_cast<uint8_t *>(mapping_.map(pages_, size, MemoryPermissions::kReadWrite));
  } catch (const std::exception &thrown) {
    base::logError("No memory to record into: %s.", thrown.what());
    co_return base::errorOf(thrown);
  }
  // The hardware may deliver before its start returns.
  frames_ = frames;
  position_ = 0;
  periods_ = {};
  over_ = SystemCallError::kSuccess;
  owner_ = &connection;
  auto status = co_await recorder_.startRecording(chosen, rate, frames);
  if (dead_) {
    status = SystemCallError::kCanceled;
  }
  if (status != SystemCallError::kSuccess) {
    owner_ = nullptr;
    connection.leave();
    memory_ = nullptr;
    mapping_ = {};
    pages_ = {};
  }
  co_return status;
}

base::Async<bool> InputDevice::stop(Connection &connection) {
  auto held = co_await changes_.lock();
  if (owner_ != &connection) {
    co_return false;
  }
  connection.leave();
  changed_.notify();
  if (!dead_ && (over_ == SystemCallError::kSuccess)) {
    (void)co_await recorder_.stopRecording();
  }
  // Nothing is delivered any more. What the caller was given stays readable until it lets it go.
  owner_ = nullptr;
  memory_ = nullptr;
  mapping_ = {};
  pages_ = {};
  co_return true;
}

void InputDevice::deliver(const void *samples, uint64_t time, uint64_t lost) {
  position_ += lost;
  auto position = position_;
  position_ += frames_;
  if (!memory_ || (over_ != SystemCallError::kSuccess)) {
    return;
  }
  auto place = periods_.place();
  auto size = size_t{frames_} * kFrameBytes;
  memcpy(memory_ + place * size, samples, size);
  std::atomic_thread_fence(std::memory_order_release);
  periods_.filled({place, time, position});
  changed_.notify();
}

void InputDevice::ended(SystemCallError status) {
  if (owner_ && (over_ == SystemCallError::kSuccess)) {
    over_ = status;
    changed_.notify();
  }
}

void InputDevice::shutdown() {
  dead_ = true;
  changed_.notify();
}

void InputDevice::close() {
  shutdown();
  for (const auto &connection : connections_) {
    connection->end();
  }
}

bool InputDevice::finished() const {
  return std::ranges::all_of(connections_,
                             [](const auto &connection) { return connection->finished(); });
}
} // namespace desktop::audio_input
