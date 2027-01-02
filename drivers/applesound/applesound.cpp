/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Driver of a Mac's headphone jack
 *   Desktop Drivers
 **********************************************************/
#include "../admac/admac.h"
#include "../admac/recording.h"
#include "../audio/input.h"
#include "../audio/output.h"
#include "../registers/block.h"
#include "../registers/companion.h"
#include "../registers/memory.h"
#include "clock.h"
#include "jack.h"
#include "port.h"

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
#include <chrono>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <exception>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The headphone jack of a Mac: what is plugged into it plays, and records if it has a microphone.
// Its codec is on one of the processor's sound ports, which has a DMA controller and a clock. The
// other ports are the speakers', which nothing here uses. See drivers/audio.md#a-macs-sound.
namespace desktop::apple_sound {
namespace {
// The devices it is made of, of which the first is the one that is opened.
constexpr std::string_view kCodec = "dt:cirrus,cs42l84";

// The port the codec is on, which only the description of the whole machine's sound says.
constexpr unsigned kPort = 2;

constexpr uint32_t kRate = 48000;
constexpr uint32_t kChannels = 2;

// A sample is 32 bits on the way, with its 16 the highest.
constexpr unsigned kSampleShift = 16;
constexpr uint32_t kFrameBytes = kChannels * sizeof(int32_t);

// What plays is taken this many frames at a time, and so many pieces ahead.
constexpr uint32_t kPlayFrames = 192;
constexpr uint32_t kPlayPieces = 3;
constexpr std::chrono::microseconds kPlayReserve{uint64_t{kPlayPieces} * kPlayFrames * 1'000'000 /
                                                 kRate};

constexpr uint32_t kLeastFrames = 128;
constexpr uint32_t kMostFrames = 1024;

// A stream that moves nothing for two looks this far apart has failed, in microseconds.
constexpr uint64_t kPatience = 500'000;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

void standStill(uint32_t microseconds) {
  for (auto until = now() + microseconds + 1; now() < until;) {
  }
}
} // namespace

// The port and what is plugged in, as a device that plays and records. It is made once and never
// destroyed, since what waits for its interrupt refers to it.
class Sound final : public audio_output::Player, public audio_input::Recorder {
public:
  explicit Sound(base::Executor &executor)
      : output(executor, *this), input(executor, *this), executor_(executor), changes_(executor) {
    output.describe({.rates = {kRate}, .reserve = kPlayReserve});
    input.describe({.rates = {kRate}, .minFrames = kLeastFrames, .maxFrames = kMostFrames});
  }

  // Takes the port. False, with why in `reason`, if it cannot be used.
  base::Async<bool> attach(base::Device device, rpc::DevicetreeNode::Client &node,
                           rpc::DeviceManager::Client &manager, std::string &reason);

  // Takes the codec, and lists what is plugged into it once the port is there too.
  base::Task follow(std::string name, base::Channel transport);

  base::Async<SystemCallError> preparePlayback(const std::string &output, uint32_t rate) override;
  base::Async<SystemCallError> startPlayback() override;
  base::Async<bool> stopPlayback() override;
  void submitted() override {}

  base::Async<SystemCallError> startRecording(const std::string &input, uint32_t rate,
                                              uint32_t frames) override;
  base::Async<bool> stopRecording() override;

  // Holds both where they are for as long as the machine sleeps.
  base::Async<bool> suspend();
  base::Async<bool> resume();

  audio_output::OutputDevice output;
  audio_input::InputDevice input;

private:
  // One direction: whether it is ready or moving, or moves again once the machine wakes, the piece
  // that is done with next, and when one last was.
  struct Stream {
    bool ready = false;
    bool running = false;
    bool held = false;
    uint32_t next = 0;
    uint64_t progressed = 0;

    // Tells one session from the next, for what watches it.
    uint64_t run = 0;
  };

  void publish();

  // Turns the converters of a direction on, and the clocks for the first, and off again.
  base::Async<bool> turn(Direction direction, bool on);

  void play();
  void record();
  void halt(Direction direction);

  // Fills a piece with what comes next, and gives it to the channel.
  void fill(uint32_t piece);

  base::Task pump();
  void played(uint32_t pieces);
  void recorded(uint32_t pieces);
  base::Task watch(Direction direction, uint64_t run);

  Stream &streamOf(Direction direction) {
    return (direction == Direction::kPlay) ? playing_ : recording_;
  }

  base::Executor &executor_;
  base::Device device_;
  drivers::Registers portRegisters_;
  drivers::Registers adapterRegisters_;
  drivers::Registers dmaRegisters_;
  drivers::Registers clockRegisters_;
  base::Interrupt interrupt_;

  // What drives them, once they are there.
  struct Hardware {
    Hardware(Sound &sound, unsigned output, Division rate)
        : ports(sound.portRegisters_.base()), adapters(sound.adapterRegisters_.base()),
          dma(sound.dmaRegisters_.base()), clocks(sound.clockRegisters_.base()),
          port(ports, adapters, kPort, standStill),
          toCodec(dma, port.channel(Direction::kPlay), output),
          fromCodec(dma, port.channel(Direction::kRecord), output),
          recording(fromCodec, admac::Frame::kTwo, kFrameBytes, kRate), rate(rate) {}

    drivers::MappedBlock ports;
    drivers::MappedBlock adapters;
    drivers::MappedBlock dma;
    drivers::MappedBlock clocks;
    Port port;
    admac::Channel toCodec;
    admac::Channel fromCodec;
    admac::Recording recording;
    Division rate;
  };
  std::unique_ptr<Hardware> hardware_;
  std::unique_ptr<Jack> jack_;
  std::optional<drivers::Memory> playMemory_;
  std::optional<drivers::Memory> recordMemory_;

  // Held while a direction starts or stops, and from a suspend until waking.
  base::AsyncMutex changes_;
  std::optional<base::AsyncMutex::Guard> suspended_;

  Stream playing_;
  Stream recording_;

  // How many submitted frames each piece being played holds, and the samples of one.
  std::array<uint32_t, kPlayPieces> held_{};
  std::array<int16_t, size_t{kPlayFrames} * kChannels> samples_{};
  uint64_t late_ = 0;

  // The frames of a recording's period, and the samples of one.
  uint32_t periodFrames_ = 0;
  std::vector<int16_t> period_;
};

base::Async<bool> Sound::attach(base::Device device, rpc::DevicetreeNode::Client &node,
                                rpc::DeviceManager::Client &manager, std::string &reason) {
  device_ = std::move(device);
  auto powered = co_await node.powerOnRequest().send();
  if (!powered.ok()) {
    reason = "it has no power";
    co_return false;
  }

  portRegisters_ = co_await drivers::window(manager, 0);
  adapterRegisters_ = co_await drivers::window(manager, 1);
  auto dma = co_await drivers::companion(node, manager, "dmas");
  auto clocks = co_await drivers::companion(node, manager, "clocks");
  if ((portRegisters_.size() < (kPort + 1) * kPortStride) ||
      (adapterRegisters_.size() < (kPort + 1) * kAdapterStride) || !dma ||
      (dma->registers.size() < admac::kRegistersSize) || !dma->interrupt.valid() ||
      !dma->node.valid() || !clocks || (clocks->registers.size() < (kPort + 1) * kClockStride) ||
      !clocks->node.valid()) {
    reason = "it arrived without what it needs";
    co_return false;
  }
  dmaRegisters_ = std::move(dma->registers);
  clockRegisters_ = std::move(clocks->registers);
  interrupt_ = std::move(dma->interrupt);

  base::rpc::Client dmaTransport(executor_, std::move(dma->node),
                                 rpc::DevicetreeNode::kInterfaceId);
  base::rpc::Client clockTransport(executor_, std::move(clocks->node),
                                   rpc::DevicetreeNode::kInterfaceId);
  rpc::DevicetreeNode::Client dmaNode(dmaTransport);
  rpc::DevicetreeNode::Client clockNode(clockTransport);
  dmaTransport.start();
  clockTransport.start();
  auto wired = co_await drivers::cells(dmaNode, "interrupts-extended");
  auto source = co_await clockNode.clockRequest().send();
  dmaTransport.stop();
  clockTransport.stop();
  auto output = wired ? admac::connectedOutput(*wired) : std::nullopt;
  auto rate = source.ok() ? divide(source.results().getHertz(), kRate * kFrameBits) : std::nullopt;
  if (!output || !rate) {
    reason = "the devicetree does not say how it is wired";
    co_return false;
  }

  // Nothing that firmware started still runs after this.
  auto reset = co_await node.resetRequest().send();
  if (!reset.ok()) {
    reason = "it could not be reset";
    co_return false;
  }
  hardware_ = std::make_unique<Hardware>(*this, *output, *rate);
  hardware_->port.quiet();
  playMemory_ = drivers::allocate(device_, size_t{kPlayPieces} * kPlayFrames * kFrameBytes);
  recordMemory_ =
      drivers::allocate(device_, size_t{admac::Recording::kPieces} * kMostFrames * kFrameBytes);
  executor_.spawn(pump());
  publish();
  co_return true;
}

base::Task Sound::follow(std::string name, base::Channel transport) {
  auto jack = std::make_unique<Jack>(executor_, std::move(name), std::move(transport));
  auto *started = jack.get();
  jack_ = std::move(jack);
  (void)co_await started->start([this] { publish(); });
}

void Sound::publish() {
  auto plug = (hardware_ && jack_) ? jack_->plug() : Jack::Plug::kNone;
  std::vector<audio_output::Output> outputs;
  std::vector<audio_input::Input> inputs;
  if (plug != Jack::Plug::kNone) {
    outputs.push_back({"headphones", "Headphones", "mac:headphones", audio_output::Kind::BUILT_IN});
  }
  if (plug == Jack::Plug::kHeadset) {
    inputs.push_back(
        {"headset", "Headset microphone", "mac:headset-microphone", audio_input::Kind::HEADSET});
  }
  output.publish(std::move(outputs));
  input.publish(std::move(inputs));
}

base::Async<bool> Sound::turn(Direction direction, bool on) {
  auto &other = (direction == Direction::kPlay) ? recording_ : playing_;
  auto &hardware = *hardware_;
  if (on && !other.ready) {
    startClock(hardware.clocks, kPort, hardware.rate);
    hardware.port.startClocks();
  }
  streamOf(direction).ready = on;
  auto done =
      (direction == Direction::kPlay) ? co_await jack_->play(on) : co_await jack_->record(on);
  if (!on && !other.ready) {
    hardware.port.stopClocks();
    stopClock(hardware.clocks, kPort);
  }
  co_return done;
}

base::Async<SystemCallError> Sound::preparePlayback(const std::string &, uint32_t) {
  auto lock = co_await changes_.lock();
  if (!hardware_ || !jack_ || (jack_->plug() == Jack::Plug::kNone)) {
    co_return SystemCallError::kNotFound;
  }
  if (!co_await turn(Direction::kPlay, true)) {
    (void)co_await turn(Direction::kPlay, false);
    co_return SystemCallError::kNotReady;
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> Sound::startPlayback() {
  auto lock = co_await changes_.lock();
  if (!playing_.ready) {
    co_return SystemCallError::kNotReady;
  }
  late_ = 0;
  play();
  co_return SystemCallError::kSuccess;
}

base::Async<bool> Sound::stopPlayback() {
  auto lock = co_await changes_.lock();
  halt(Direction::kPlay);
  co_return !playing_.ready || co_await turn(Direction::kPlay, false);
}

base::Async<SystemCallError> Sound::startRecording(const std::string &, uint32_t, uint32_t frames) {
  auto lock = co_await changes_.lock();
  if (!hardware_ || !jack_ || (jack_->plug() != Jack::Plug::kHeadset)) {
    co_return SystemCallError::kNotFound;
  }
  if (!co_await turn(Direction::kRecord, true)) {
    (void)co_await turn(Direction::kRecord, false);
    co_return SystemCallError::kNotReady;
  }
  periodFrames_ = frames;
  record();
  co_return SystemCallError::kSuccess;
}

base::Async<bool> Sound::stopRecording() {
  auto lock = co_await changes_.lock();
  halt(Direction::kRecord);
  co_return !recording_.ready || co_await turn(Direction::kRecord, false);
}

void Sound::play() {
  auto &hardware = *hardware_;
  playing_.running = true;
  playing_.next = 0;
  playing_.progressed = now();
  hardware.port.prepare(Direction::kPlay);
  hardware.toCodec.prepare(admac::Frame::kTwo);
  for (uint32_t piece = 0; piece < kPlayPieces; ++piece) {
    fill(piece);
  }
  hardware.toCodec.start();
  hardware.port.start(Direction::kPlay);
  executor_.spawn(watch(Direction::kPlay, ++playing_.run));
}

void Sound::record() {
  auto &hardware = *hardware_;
  recording_.running = true;
  period_.assign(size_t{periodFrames_} * kChannels, 0);
  hardware.port.prepare(Direction::kRecord);
  hardware.recording.start(recordMemory_->bytes, recordMemory_->address, periodFrames_, now());
  hardware.port.start(Direction::kRecord);
  recording_.progressed = now();
  executor_.spawn(watch(Direction::kRecord, ++recording_.run));
}

// What was given to play and not played counts as played, so that a session goes on after waking.
void Sound::halt(Direction direction) {
  auto &stream = streamOf(direction);
  if (!std::exchange(stream.running, false)) {
    return;
  }
  ++stream.run;
  hardware_->port.stop(direction);
  if (direction == Direction::kRecord) {
    hardware_->recording.stop();
    return;
  }
  hardware_->toCodec.stop();
  for (auto &frames : held_) {
    output.played(std::exchange(frames, 0));
  }
  if (late_) {
    base::logInfo("The headphones ran out of sound %llu time(s).",
                  static_cast<unsigned long long>(late_));
  }
}

void Sound::fill(uint32_t piece) {
  held_[piece] = output.take(samples_.data(), kPlayFrames);
  auto into =
      reinterpret_cast<int32_t *>(playMemory_->bytes) + size_t{piece} * kPlayFrames * kChannels;
  for (size_t i = 0; i < samples_.size(); ++i) {
    into[i] = static_cast<int32_t>(static_cast<uint32_t>(samples_[i]) << kSampleShift);
  }
  base::deviceFence();
  (void)hardware_->toCodec.give(playMemory_->address + uint64_t{piece} * kPlayFrames * kFrameBytes,
                                kPlayFrames * kFrameBytes);
}

base::Task Sound::pump() {
  for (;;) {
    if (co_await base::Awaitable(executor_, interrupt_) != SystemCallError::kSuccess) {
      base::logError("Waiting for the sound ports' interrupt failed.");
      output.shutdown();
      input.shutdown();
      co_return;
    }
    auto toCodec = hardware_->toCodec.look();
    auto fromCodec = hardware_->fromCodec.look();
    (void)interrupt_.acknowledge();
    if (toCodec.failed || fromCodec.failed) {
      base::logError("The DMA controller of the sound ports reports an error %s.",
                     toCodec.failed ? "playing" : "recording");
    }
    if (playing_.running && toCodec.done) {
      played(toCodec.done);
    }
    if (recording_.running && fromCodec.done) {
      recorded(fromCodec.done);
    }
  }
}

void Sound::played(uint32_t pieces) {
  playing_.progressed = now();
  late_ += pieces >= kPlayPieces;
  for (; pieces; --pieces) {
    auto piece = playing_.next;
    playing_.next = (piece + 1) % kPlayPieces;
    output.played(held_[piece]);
    fill(piece);
  }
}

void Sound::recorded(uint32_t pieces) {
  recording_.progressed = now();
  base::deviceFence();
  hardware_->recording.arrived(
      pieces, recording_.progressed, [this](const admac::Recording::Piece &piece) {
        if (piece.lost) {
          base::logInfo("The headset's microphone lost %llu frames.",
                        static_cast<unsigned long long>(piece.lost));
        }
        const auto *from = reinterpret_cast<const int32_t *>(piece.bytes);
        for (size_t frame = 0; frame < periodFrames_; ++frame) {
          period_[frame * 2] = period_[frame * 2 + 1] =
              static_cast<int16_t>(from[frame * kChannels] >> kSampleShift);
        }
        input.deliver(period_.data(), piece.time, piece.lost);
      });
}

base::Task Sound::watch(Direction direction, uint64_t run) {
  auto &stream = streamOf(direction);
  auto timer = base::Timer::create();
  std::optional<uint64_t> still;
  for (;;) {
    timer.setAfter(std::chrono::microseconds(kPatience));
    (void)co_await base::Awaitable(executor_, timer.handle());
    if (run != stream.run) {
      co_return;
    }

    // If this process stood still instead, the first look may come before the interrupt's turn.
    if (now() - stream.progressed < kPatience) {
      still.reset();
    } else if (std::exchange(still, stream.progressed) == stream.progressed) {
      break;
    }
  }
  base::logError("The headphone jack stopped %s.",
                 (direction == Direction::kPlay) ? "playing" : "recording");
  auto lock = co_await changes_.lock();
  if (run != stream.run) {
    co_return;
  }
  halt(direction);
  (void)co_await turn(direction, false);
  if (direction == Direction::kPlay) {
    output.shutdown();
  } else {
    input.ended(SystemCallError::kTimedOut);
  }
}

base::Async<bool> Sound::suspend() {
  suspended_.emplace(co_await changes_.lock());
  for (auto direction : {Direction::kPlay, Direction::kRecord}) {
    streamOf(direction).held = streamOf(direction).running;
    halt(direction);
  }
  co_return true;
}

base::Async<bool> Sound::resume() {
  if (std::exchange(playing_.held, false)) {
    play();
  }
  if (std::exchange(recording_.held, false)) {
    record();
  }
  suspended_.reset();
  co_return true;
}

// Opens the port for its callers. The codec is never opened.
class Provider final : public rpc::DeviceProvider::Service {
public:
  Provider(base::Executor &executor, base::Channel channel, Sound *sound)
      : sound_(sound), server_(executor, std::move(channel), *this) {
    server_.start();
  }

  base::rpc::Handled connect(ConnectContext context) override {
    if (!sound_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto client = context.paramHandles.client.take();
    if (context.params().getClass() == "audio-input") {
      sound_->input.connect(std::move(client));
    } else {
      sound_->output.connect(std::move(client));
    }
    context.reply();
    co_return;
  }

  // Neither the port nor the codec keeps what it was told without power.
  base::rpc::Handled suspend(SuspendContext context) override {
    if (!context.params().getIdle()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (sound_) {
      (void)co_await sound_->suspend();
    }
    context.results().setKeepsPower(true);
    context.reply();
  }

  base::rpc::Handled resume(ResumeContext context) override {
    if (sound_) {
      (void)co_await sound_->resume();
    }
    context.reply();
  }

private:
  Sound *sound_;
  rpc::DeviceProvider::Server server_;
};

class Driver final : public rpc::DriverProvider::Service, public rpc::Provider::Service {
public:
  explicit Driver(base::Executor &executor) : executor_(executor), sound_(executor) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto caller = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), *this);
    caller->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    auto identifiers = description.getIdentifiers();
    auto codec = std::any_of(identifiers.begin(), identifiers.end(),
                             [](auto each) { return kCodec == each.cStr(); });
    std::string reason = "it arrived without what it needs";
    auto taken = false;
    try {
      taken = codec ? takeCodec(context, name) : co_await takePort(context, reason);
    } catch (const std::exception &thrown) {
      reason = thrown.what();
    }
    if (!taken) {
      base::logError("Could not take %s: %s.", name.c_str(), reason.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    providers_.push_back(
        std::make_unique<Provider>(executor_, std::move(pair.first), codec ? nullptr : &sound_));
    context.handles.provider = std::move(pair.second);
    context.results().setPart(codec);
    if (!codec) {
      context.results().setReset(true);
      context.results().initPresents(1).set(0, "audio-input");
      base::logInfo("Took %s.", name.c_str());
    }
    context.reply();
  }

private:
  bool takeCodec(BindContext &context, const std::string &name) {
    auto transport = context.paramHandles.transport.take();
    if (!transport.valid()) {
      return false;
    }
    executor_.spawn(sound_.follow(name, std::move(transport)));
    return true;
  }

  base::Async<bool> takePort(BindContext &context, std::string &reason) {
    base::Device device = context.paramHandles.access.take();
    base::Channel nodeEnd = context.paramHandles.transport.take();
    base::Channel managerEnd = context.paramHandles.manager.take();
    if (!device.valid() || !nodeEnd.valid() || !managerEnd.valid()) {
      co_return false;
    }
    base::rpc::Client nodeTransport(executor_, std::move(nodeEnd),
                                    rpc::DevicetreeNode::kInterfaceId);
    base::rpc::Client managerTransport(executor_, std::move(managerEnd),
                                       rpc::DeviceManager::kInterfaceId);
    rpc::DevicetreeNode::Client node(nodeTransport);
    rpc::DeviceManager::Client manager(managerTransport);
    nodeTransport.start();
    managerTransport.start();
    auto attached = co_await sound_.attach(std::move(device), node, manager, reason);
    nodeTransport.stop();
    managerTransport.stop();
    co_return attached;
  }

  base::Executor &executor_;
  Sound sound_;
  std::vector<std::unique_ptr<Provider>> providers_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_sound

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

  desktop::apple_sound::Driver driver(executor);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), driver);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
