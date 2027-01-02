/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Driver of the built-in microphones of a Mac
 *   Desktop Drivers
 **********************************************************/
#include "../admac/recording.h"
#include "../audio/input.h"
#include "../registers/block.h"
#include "../registers/companion.h"
#include "../registers/memory.h"
#include "../rtkit/coprocessor.h"
#include "endpoint.h"
#include "microphones.h"

#include <algorithm>
#include <array>
#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <chrono>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>

// The always-on processor of a Mac, for the microphones it has. It turns them on and filters them,
// and a DMA controller beside it moves their samples to memory. See
// drivers/audio.md#a-macs-microphones.
namespace desktop::apple_aop {
namespace {
// Its memory says where its arguments are and how long they are, and another window runs it.
constexpr size_t kArgumentsAt = 0x22c;
constexpr size_t kArgumentsSize = 0x230;
constexpr size_t kMostArguments = 0x4000;
constexpr size_t kProcessorControl = 0x44;
constexpr uint32_t kProcessorRun = 1u << 4;

// Its own endpoints that have services.
constexpr uint32_t kFirstEndpoint = 0x20;
constexpr uint32_t kLastEndpoint = 0x2e;

// The DMA controller's channel for the microphones, and how many of their frames it moves whole
// bursts of.
constexpr unsigned kChannel = 1;
constexpr uint32_t kBurstFrames = 4;

constexpr uint32_t kChannels = 2;
constexpr uint32_t kLeastFrames = 128;
constexpr uint32_t kMostFrames = 1024;

// How long it may take over each thing, and how far apart two looks are between which a recording
// that gets nothing has failed, in microseconds.
constexpr uint64_t kPatience = 2'000'000;
constexpr uint64_t kRecordPatience = 500'000;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}
} // namespace

// The microphones, as a device that records. It is made once and never destroyed, since what waits
// for its interrupts refers to it.
class Microphones final : public audio_input::Recorder {
public:
  Microphones(base::Executor &executor, std::string name, base::Device device)
      : input(executor, *this), executor_(executor), name_(std::move(name)),
        device_(std::move(device)), told_(executor), changes_(executor) {
    input.describe({.rates = {kRate}, .minFrames = kLeastFrames, .maxFrames = kMostFrames});
  }

  // Starts the processor and sets its microphones up. False, with why in `reason`, if it cannot be.
  base::Async<bool> attach(rpc::DevicetreeNode::Client &node, rpc::DeviceManager::Client &manager,
                           std::string &reason);

  base::Async<SystemCallError> startRecording(const std::string &input, uint32_t rate,
                                              uint32_t frames) override;
  base::Async<bool> stopRecording() override;

  // Holds a recording where it is for as long as the machine sleeps.
  base::Async<bool> suspend();
  base::Async<bool> resume();

  audio_input::InputDevice input;

private:
  base::Async<bool> wake(std::string &reason);
  rtkit::Host host();
  bool open(uint32_t number);

  // Calls the service for sound, and returns whether it did as it was asked.
  base::Async<bool> call(const Message &message);
  base::Async<bool> turn(Power power);
  base::Async<bool> within(std::function<bool()> reached);
  base::Task remind();

  base::Async<bool> record();
  base::Async<bool> halt();
  base::Task pump();
  void take(const admac::Recording::Piece &piece);
  base::Task watch(uint64_t run);

  base::Executor &executor_;
  std::string name_;
  base::Device device_;
  drivers::Registers memory_;
  drivers::Registers processor_;
  drivers::Registers dmaRegisters_;
  base::Interrupt interrupt_;

  std::unique_ptr<rtkit::Coprocessor> coprocessor_;
  std::map<uint32_t, std::unique_ptr<Endpoint>> endpoints_;
  std::vector<drivers::Memory> shared_;
  base::Waiters told_;

  // Its service for sound.
  Endpoint *service_ = nullptr;
  uint32_t serviceChannel_ = 0;
  uint32_t turns_ = 0;

  struct Path {
    Path(volatile uint8_t *registers, unsigned output)
        : registers(registers), channel(this->registers, kChannel, output),
          recording(channel, admac::Frame::kFour, kFrameBytes, kRate) {}

    drivers::MappedBlock registers;
    admac::Channel channel;
    admac::Recording recording;
  };
  std::unique_ptr<Path> path_;
  std::optional<drivers::Memory> samples_;

  // Held while a recording starts or stops, and from a suspend until waking.
  base::AsyncMutex changes_;
  std::optional<base::AsyncMutex::Guard> suspended_;
  bool running_ = false;
  bool held_ = false;

  // Whether the microphones are on. The processor takes the DMA controller's power away with
  // theirs, and the machine stops if its registers are used without.
  bool on_ = false;

  // Tells one recording from the next, for what watches it.
  uint64_t run_ = 0;

  // A period, how much of it is filled, and how many frames were lost before it.
  uint32_t periodFrames_ = 0;
  uint32_t filled_ = 0;
  uint64_t lost_ = 0;
  uint32_t pieceFrames_ = 0;
  std::vector<std::array<int16_t, kChannels>> period_;
  Mixer mixer_;
};

base::Async<bool> Microphones::attach(rpc::DevicetreeNode::Client &node,
                                      rpc::DeviceManager::Client &manager, std::string &reason) {
  auto powered = co_await node.powerOnRequest().send();
  if (!powered.ok()) {
    reason = "it has no power";
    co_return false;
  }
  memory_ = co_await drivers::window(manager, 0);
  processor_ = co_await drivers::window(manager, 1);
  auto mailbox = co_await drivers::companion(node, manager, "mboxes");
  auto dma = co_await drivers::companion(node, manager, "dmas");
  if ((memory_.size() < kArgumentsSize + sizeof(uint32_t)) ||
      (processor_.size() < kProcessorControl + sizeof(uint32_t)) || !mailbox || !dma ||
      (dma->registers.size() < admac::kRegistersSize) || !dma->interrupt.valid() ||
      !dma->node.valid()) {
    reason = "it arrived without what it needs";
    co_return false;
  }
  dmaRegisters_ = std::move(dma->registers);
  interrupt_ = std::move(dma->interrupt);

  base::rpc::Client transport(executor_, std::move(dma->node), rpc::DevicetreeNode::kInterfaceId);
  rpc::DevicetreeNode::Client controller(transport);
  transport.start();
  auto wired = co_await drivers::cells(controller, "interrupts-extended");
  transport.stop();
  auto output = wired ? admac::connectedOutput(*wired) : std::nullopt;
  if (!output) {
    reason = "the devicetree does not say how it is wired";
    co_return false;
  }
  path_ = std::make_unique<Path>(dmaRegisters_.base(), *output);
  samples_ =
      drivers::allocate(device_, size_t{admac::Recording::kPieces} * kMostFrames * kFrameBytes);

  coprocessor_ =
      std::make_unique<rtkit::Coprocessor>(executor_, name_, std::move(*mailbox), host());
  if (!co_await wake(reason)) {
    co_return false;
  }
  for (const auto &message : setUp()) {
    if (!co_await call(message)) {
      reason = "its microphones could not be set up";
      co_return false;
    }
  }
  coprocessor_->onFailure([this] {
    on_ = false;
    told_.notify();
    input.shutdown();
  });
  executor_.spawn(pump());
  input.publish({{"microphone", "Microphone", "mac:microphone", audio_input::Kind::WIRED}});
  co_return true;
}

// Runs the processor, which the boot loader has loaded and not started, and finds its service for
// sound. It starts once: what it was told and the memory it was given are gone with the driver that
// ran it before.
base::Async<bool> Microphones::wake(std::string &reason) {
  drivers::MappedBlock memory(memory_.base());
  drivers::MappedBlock processor(processor_.base());
  if (processor.read(kProcessorControl) & kProcessorRun) {
    reason = "it already runs, and starts only once";
    co_return false;
  }
  size_t at = memory.read(kArgumentsAt);
  size_t size = memory.read(kArgumentsSize);
  if ((at % sizeof(uint32_t)) || (size > kMostArguments) || (at > memory_.size()) ||
      (size + sizeof(uint32_t) > memory_.size() - at)) {
    reason = "its memory does not say where its arguments are";
    co_return false;
  }
  std::vector<uint32_t> words((size + sizeof(uint32_t) - 1) / sizeof(uint32_t));
  for (size_t index = 0; index < words.size(); ++index) {
    words[index] = memory.read(at + index * sizeof(uint32_t));
  }
  auto changed = words;
  if (!prepare({reinterpret_cast<uint8_t *>(changed.data()), size})) {
    reason = "its arguments are not what they should be";
    co_return false;
  }
  for (size_t index = 0; index < words.size(); ++index) {
    if (changed[index] != words[index]) {
      memory.write(at + index * sizeof(uint32_t), changed[index]);
    }
  }
  base::deviceFence();
  processor.change(kProcessorControl, kProcessorRun, kProcessorRun);

  if (!co_await coprocessor_->start()) {
    reason = coprocessor_->failure();
    co_return false;
  }
  for (auto number = kFirstEndpoint; number <= kLastEndpoint; ++number) {
    if (open(number)) {
      endpoints_[number]->start();
    }
  }
  if (!co_await within([this] { return service_ != nullptr; })) {
    reason = "it has no service for sound";
    co_return false;
  }
  co_return true;
}

rtkit::Host Microphones::host() {
  rtkit::Host host;
  host.allocate = [this](size_t size) -> std::optional<uint64_t> {
    try {
      shared_.push_back(drivers::allocate(device_, size));
    } catch (const std::exception &) {
      return std::nullopt;
    }
    std::memset(shared_.back().bytes, 0, shared_.back().size);
    return shared_.back().address;
  };
  host.find = [this](uint64_t address, size_t size)->const volatile uint8_t * {
    for (const auto &memory : shared_) {
      if ((address >= memory.address) && (address - memory.address <= memory.size) &&
          (size <= memory.size - (address - memory.address))) {
        return memory.bytes + (address - memory.address);
      }
    }
    base::logDebug("%s keeps %zu bytes at %llx.", name_.c_str(), size,
                   static_cast<unsigned long long>(address));
    return nullptr;
  };
  host.log = [this](const std::string &line) {
    base::logDebug("%s: %s", name_.c_str(), line.c_str());
  };
  return host;
}

bool Microphones::open(uint32_t number) {
  Endpoint::Host host;
  host.allocate = [this](size_t size) -> std::optional<rtkit::Shared> {
    try {
      shared_.push_back(drivers::allocate(device_, size));
    } catch (const std::exception &) {
      return std::nullopt;
    }
    std::memset(shared_.back().bytes, 0, shared_.back().size);
    return rtkit::Shared{shared_.back().bytes, shared_.back().address};
  };
  host.send = [this, number](uint64_t message) { coprocessor_->send(number, message); };
  host.fence = [] { base::deviceFence(); };
  host.announced = [this, number](uint32_t channel, const std::string &name) {
    base::logDebug("%s has %s on endpoint %#x.", name_.c_str(), name.c_str(), number);
    if (name == kAudioService) {
      service_ = endpoints_[number].get();
      serviceChannel_ = channel;
      told_.notify();
    }
  };
  auto endpoint = std::make_unique<Endpoint>(std::move(host));
  auto taken =
      coprocessor_->open(number, [this, number, endpoint = endpoint.get()](uint64_t message) {
        if (!endpoint->take(message)) {
          base::logWarning("%s sent %s on endpoint %#x.", name_.c_str(),
                           endpoint->failure().c_str(), number);
        }
      });
  if (taken) {
    endpoints_[number] = std::move(endpoint);
  }
  return taken;
}

base::Async<bool> Microphones::call(const Message &message) {
  auto result = std::make_shared<std::optional<uint32_t>>();
  auto called = service_->call(serviceChannel_, message, [this, result](uint32_t answer) {
    *result = answer;
    told_.notify();
  });
  if (!called || !co_await within([result] { return result->has_value(); })) {
    base::logError("%s did not answer.", name_.c_str());
    co_return false;
  }
  if (**result) {
    base::logError("%s refused with %#x.", name_.c_str(), **result);
  }
  co_return !**result;
}

base::Async<bool> Microphones::turn(Power power) {
  co_return co_await call(apple_aop::turn(power, ++turns_));
}

// Waits for something it says. False if that takes too long, or it has failed.
base::Async<bool> Microphones::within(std::function<bool()> reached) {
  auto until = now() + kPatience;
  executor_.spawn(remind());
  while (!reached()) {
    if (!coprocessor_->failure().empty() || (now() >= until)) {
      co_return false;
    }
    co_await told_;
  }
  co_return true;
}

base::Task Microphones::remind() {
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::microseconds(kPatience));
  (void)co_await base::Awaitable(executor_, timer.handle());
  told_.notify();
}

base::Async<SystemCallError> Microphones::startRecording(const std::string &, uint32_t,
                                                         uint32_t frames) {
  auto lock = co_await changes_.lock();
  periodFrames_ = frames;
  co_return co_await record() ? SystemCallError::kSuccess : SystemCallError::kNotReady;
}

base::Async<bool> Microphones::stopRecording() {
  auto lock = co_await changes_.lock();
  co_return co_await halt();
}

base::Async<bool> Microphones::record() {
  filled_ = 0;
  lost_ = 0;
  mixer_.reset();
  period_.assign(periodFrames_, {});
  pieceFrames_ = periodFrames_ / kBurstFrames * kBurstFrames;
  running_ = true;
  if (!co_await turn(Power::kReady) || !co_await turn(Power::kOn)) {
    (void)co_await halt();
    co_return false;
  }
  on_ = true;
  told_.notify();
  path_->recording.start(samples_->bytes, samples_->address, pieceFrames_, now());
  executor_.spawn(watch(++run_));
  co_return true;
}

base::Async<bool> Microphones::halt() {
  if (!std::exchange(running_, false)) {
    co_return true;
  }
  ++run_;
  auto ready = co_await turn(Power::kReadyAgain);
  if (std::exchange(on_, false) && ready) {
    path_->recording.stop();
  }
  auto off = co_await turn(Power::kOff);
  co_return (ready && off);
}

base::Task Microphones::pump() {
  for (;;) {
    if (co_await base::Awaitable(executor_, interrupt_) != SystemCallError::kSuccess) {
      base::logError("Waiting for the microphones' interrupt failed.");
      input.shutdown();
      co_return;
    }

    // What came too late waits for the next recording, which starts with the controller cleared.
    while (!on_) {
      co_await told_;
    }
    auto progress = path_->channel.look();
    (void)interrupt_.acknowledge();
    if (progress.failed) {
      base::logError("The DMA controller of the microphones reports an error.");
    }
    if (running_ && progress.done) {
      base::deviceFence();
      path_->recording.arrived(progress.done, now(),
                               [this](const admac::Recording::Piece &piece) { take(piece); });
    }
  }
}

void Microphones::take(const admac::Recording::Piece &piece) {
  if (piece.lost) {
    base::logInfo("The microphones lost %llu frames.", static_cast<unsigned long long>(piece.lost));
    lost_ += piece.lost;
  }
  for (uint32_t index = 0; index < pieceFrames_; ++index) {
    float frame[kMicrophones];
    std::memcpy(frame, piece.bytes + size_t{index} * kFrameBytes, sizeof(frame));
    auto sample = mixer_.mix(frame);
    period_[filled_++] = {sample, sample};
    if (filled_ == periodFrames_) {
      auto end = piece.time + uint64_t{index + 1} * 1'000'000 / kRate;
      auto length = uint64_t{periodFrames_} * 1'000'000 / kRate;
      input.deliver(period_.data(), end - std::min(end, length), std::exchange(lost_, 0));
      filled_ = 0;
    }
  }
}

base::Task Microphones::watch(uint64_t run) {
  auto timer = base::Timer::create();
  std::optional<uint64_t> still;
  for (;;) {
    timer.setAfter(std::chrono::microseconds(kRecordPatience));
    (void)co_await base::Awaitable(executor_, timer.handle());
    if (run != run_) {
      co_return;
    }

    // If this process stood still instead, the first look may come before the interrupt's turn.
    auto progressed = path_->recording.progressed();
    if (now() - progressed < kRecordPatience) {
      still.reset();
    } else if (std::exchange(still, progressed) == progressed) {
      break;
    }
  }
  base::logError("The microphones stopped recording.");
  auto lock = co_await changes_.lock();
  if (run == run_) {
    (void)co_await halt();
    input.ended(SystemCallError::kTimedOut);
  }
}

base::Async<bool> Microphones::suspend() {
  suspended_.emplace(co_await changes_.lock());
  held_ = running_;
  co_return co_await halt();
}

base::Async<bool> Microphones::resume() {
  if (std::exchange(held_, false) && !co_await record()) {
    input.ended(SystemCallError::kTimedOut);
  }
  suspended_.reset();
  co_return true;
}

class Provider final : public rpc::DeviceProvider::Service {
public:
  Provider(base::Executor &executor, base::Channel channel, Microphones &microphones)
      : microphones_(microphones), server_(executor, std::move(channel), *this) {
    server_.start();
  }

  base::rpc::Handled connect(ConnectContext context) override {
    microphones_.input.connect(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

  // The processor cannot be started again once it has lost power.
  base::rpc::Handled suspend(SuspendContext context) override {
    if (!context.params().getIdle()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    (void)co_await microphones_.suspend();
    context.results().setKeepsPower(true);
    context.reply();
  }

  base::rpc::Handled resume(ResumeContext context) override {
    (void)co_await microphones_.resume();
    context.reply();
  }

private:
  Microphones &microphones_;
  rpc::DeviceProvider::Server server_;
};

class Driver final : public rpc::DriverProvider::Service, public rpc::Provider::Service {
public:
  explicit Driver(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto caller = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), *this);
    caller->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  base::rpc::Handled bind(BindContext context) override {
    std::string name = context.params().getDevice().getName().cStr();
    std::string reason = "it arrived without what it needs";
    Microphones *taken = nullptr;
    try {
      taken = co_await take(context, name, reason);
    } catch (const std::exception &thrown) {
      reason = thrown.what();
    }
    if (!taken) {
      base::logError("Could not take %s: %s.", name.c_str(), reason.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto pair = base::Channel::create();
    providers_.push_back(std::make_unique<Provider>(executor_, std::move(pair.first), *taken));
    context.handles.provider = std::move(pair.second);
    base::logInfo("Took %s.", name.c_str());
    context.reply();
  }

private:
  base::Async<Microphones *> take(BindContext &context, const std::string &name,
                                  std::string &reason) {
    base::Device device = context.paramHandles.access.take();
    base::Channel nodeEnd = context.paramHandles.transport.take();
    base::Channel managerEnd = context.paramHandles.manager.take();
    if (!device.valid() || !nodeEnd.valid() || !managerEnd.valid()) {
      co_return nullptr;
    }
    base::rpc::Client nodeTransport(executor_, std::move(nodeEnd),
                                    rpc::DevicetreeNode::kInterfaceId);
    base::rpc::Client managerTransport(executor_, std::move(managerEnd),
                                       rpc::DeviceManager::kInterfaceId);
    rpc::DevicetreeNode::Client node(nodeTransport);
    rpc::DeviceManager::Client manager(managerTransport);
    nodeTransport.start();
    managerTransport.start();
    devices_.push_back(std::make_unique<Microphones>(executor_, name, std::move(device)));
    auto attached = co_await devices_.back()->attach(node, manager, reason);
    nodeTransport.stop();
    managerTransport.stop();
    co_return attached ? devices_.back().get() : nullptr;
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<Microphones>> devices_;
  std::vector<std::unique_ptr<Provider>> providers_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_aop

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::apple_aop::Driver driver(executor);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), driver);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
