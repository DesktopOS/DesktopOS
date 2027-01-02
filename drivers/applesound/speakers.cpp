/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's speakers
 *   Desktop Drivers
 **********************************************************/
#include "speakers.h"

#include "../firmware/pins.h"
#include "../registers/companion.h"

#include <base/log.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <chrono>
#include <utility>

namespace desktop::apple_sound {
namespace {
// The port whose clocks and units they use, whose pins are the left ones'. The right ones' are the
// next port's.
constexpr unsigned kPort = 0;
constexpr uint32_t kPins = 0b11;

// A frame has a slot of 32 bits for each speaker to play, and two of 16 for each to answer in.
constexpr uint32_t kFrameBits = 256;
constexpr uint32_t kPlaySlots = kFrameBits / 32;
constexpr uint32_t kMeasuredSlots = kFrameBits / 16;

// The headset's microphone has the first place in the DMA controller's memory.
constexpr unsigned kPlace = 1;

// How often what they are like is logged, in microseconds.
constexpr uint64_t kDescribed = 5'000'000;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

base::Async<bool> pause(base::Executor &executor, uint32_t microseconds) {
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::microseconds(microseconds));
  co_return co_await base::Awaitable(executor, timer.handle()) == SystemCallError::kSuccess;
}

Wire wireFor(const speakers::Machine &machine) {
  return {.frameBits = kFrameBits,
          .play = {kPlaySlots, 32, static_cast<uint32_t>(machine.speakers.size())},
          .record = {kMeasuredSlots, 16, machine.measuredChannels},
          .pins = kPins};
}

uint32_t playBytes(const speakers::Machine &machine) {
  return static_cast<uint32_t>(machine.speakers.size() * sizeof(int32_t));
}

uint32_t measuredBytes(const speakers::Machine &machine) {
  return static_cast<uint32_t>(machine.measuredChannels * sizeof(int16_t));
}
} // namespace

Amplifier::Amplifier(base::Executor &executor, std::string name, base::Channel transport)
    : executor_(executor), name_(std::move(name)),
      transport_(executor, std::move(transport), rpc::I2cDevice::kInterfaceId),
      device_(transport_) {
  transport_.start();
}

base::Async<std::optional<size_t>> Amplifier::speaker(const speakers::Machine &machine) {
  auto opened = co_await device_.nodeRequest().send();
  if (!opened.ok()) {
    co_return std::nullopt;
  }
  nodeTransport_ = std::make_unique<base::rpc::Client>(executor_, opened.handles.node.take(),
                                                       rpc::DevicetreeNode::kInterfaceId);
  node_ = std::make_unique<rpc::DevicetreeNode::Client>(*nodeTransport_);
  nodeTransport_->start();

  auto request = node_->propertyRequest();
  request.setName("sound-name-prefix");
  auto answer = co_await request.send();
  if (!answer.ok() || !answer.results().getPresent()) {
    co_return std::nullopt;
  }
  auto bytes = answer.results().getValue();
  std::string called(reinterpret_cast<const char *>(bytes.begin()), bytes.size());
  called = called.c_str();

  // The slots it measures in are numbered in bytes.
  auto amps = co_await drivers::cells(*node_, "ti,imon-slot-no");
  auto volts = co_await drivers::cells(*node_, "ti,vmon-slot-no");
  for (size_t i = 0; i < machine.speakers.size(); ++i) {
    const auto &each = machine.speakers[i];
    if (called == each.name) {
      auto agrees = amps && volts && (amps->size() == 1) && (volts->size() == 1) &&
                    (amps->front() == each.amps * sizeof(int16_t)) &&
                    (volts->front() == each.volts * sizeof(int16_t));
      co_return agrees ? std::optional(i) : std::nullopt;
    }
  }
  co_return std::nullopt;
}

base::Async<bool> Amplifier::letRun(bool run) {
  page_ = 0;
  co_return co_await drivers::drivePin(executor_, name_, *node_, "shutdown-gpios", run) ==
      SystemCallError::kSuccess;
}

base::Async<bool> Amplifier::choose(uint8_t page) {
  if (page == page_) {
    co_return true;
  }
  auto request = device_.transferRequest();
  std::array<uint8_t, 2> bytes{amplifier::kPage, page};
  request.setWrite(capnp::Data::Reader(bytes.data(), bytes.size()));
  auto chosen = (co_await request.send()).ok();
  if (chosen) {
    page_ = page;
  }
  co_return chosen;
}

base::Async<std::optional<uint8_t>> Amplifier::read(uint8_t page, uint8_t address) {
  if (co_await choose(page)) {
    auto request = device_.transferRequest();
    request.setWrite(capnp::Data::Reader(&address, 1));
    request.setReadCount(1);
    auto answer = co_await request.send();
    if (answer.ok() && (answer.results().getRead().size() == 1)) {
      co_return answer.results().getRead()[0];
    }
  }
  base::logError("%s: register %02x:%02x could not be read.", name_.c_str(), page, address);
  co_return std::nullopt;
}

base::Async<bool> Amplifier::write(uint8_t page, uint8_t address, uint8_t value) {
  if (co_await choose(page)) {
    auto request = device_.transferRequest();
    std::array<uint8_t, 2> bytes{address, value};
    request.setWrite(capnp::Data::Reader(bytes.data(), bytes.size()));
    if ((co_await request.send()).ok()) {
      co_return true;
    }
  }
  base::logError("%s: register %02x:%02x could not be written.", name_.c_str(), page, address);
  co_return false;
}

base::Async<bool> Amplifier::check(std::span<const amplifier::Setting> settings) {
  for (const auto &setting : settings) {
    auto value = co_await read(setting.page, setting.address);
    if (!value) {
      co_return false;
    }
    if ((*value & setting.mask) != setting.value) {
      base::logError("%s: register %02x:%02x is %02x and not %02x.", name_.c_str(), setting.page,
                     setting.address, *value & setting.mask, setting.value);
      co_return false;
    }
  }
  co_return true;
}

base::Async<bool> Amplifier::setUp(const speakers::Machine &machine, size_t speaker) {
  if (!co_await write(0, amplifier::kReset, 1)) {
    co_return false;
  }
  (void)co_await pause(executor_, amplifier::kStartTime);
  auto settings = amplifier::vital(machine, speaker);
  auto others = amplifier::others(machine, speaker);
  settings.insert(settings.end(), others.begin(), others.end());
  for (const auto &setting : settings) {
    auto value = setting.value;
    if (setting.mask != 0xff) {
      auto was = co_await read(setting.page, setting.address);
      if (!was) {
        co_return false;
      }
      value |= *was & ~setting.mask;
    }
    if (!co_await write(setting.page, setting.address, value)) {
      co_return false;
    }
  }
  for (const auto &setting : amplifier::sequence()) {
    if (!co_await write(setting.page, setting.address, setting.value)) {
      co_return false;
    }
  }
  co_return co_await check(settings);
}

base::Async<bool> Amplifier::holds(const speakers::Machine &machine, size_t speaker) {
  co_return co_await check(amplifier::vital(machine, speaker));
}

base::Async<bool> Amplifier::turn(amplifier::Power power) {
  co_return co_await write(0, amplifier::kPower, static_cast<uint8_t>(power));
}

base::Async<std::string> Amplifier::fault() {
  uint8_t address = 0;
  uint8_t flags = 0;
  for (const auto &fault : amplifier::faults()) {
    if (fault.address != address) {
      auto value = co_await read(0, fault.address);
      if (!value) {
        co_return "it does not say how it is";
      }
      address = fault.address;
      flags = *value;
    }
    if (flags & fault.bits) {
      co_return fault.what;
    }
  }
  co_return std::string();
}

Speakers::Speakers(base::Executor &executor, const speakers::Machine &machine, const Parts &parts,
                   const base::Device &device, Source source, std::function<void()> changed)
    : executor_(executor), machine_(machine), parts_(parts), source_(std::move(source)),
      changed_(std::move(changed)),
      rate_(divide(parts.hertz, speakers::Protection::kRate * kFrameBits).value()),
      port_(parts_.ports, parts_.adapters, kPort, wireFor(machine), parts_.wait),
      toAmplifiers_(parts_.dma, port_.channel(Direction::kPlay), parts_.output),
      fromAmplifiers_(parts_.dma, port_.channel(Direction::kRecord), parts_.output, kPlace),
      measurements_(fromAmplifiers_, admac::Frame::kFour, measuredBytes(machine),
                    speakers::Protection::kRate, admac::Word::k16),
      playMemory_(drivers::allocate(device, size_t{kPieces} * kFrames * playBytes(machine))),
      measuredMemory_(drivers::allocate(device, size_t{admac::Recording::kPieces} * kFrames *
                                                    measuredBytes(machine))),
      protection_(machine), quietSince_(now()) {}

base::Async<bool> Speakers::start(std::vector<std::unique_ptr<Amplifier>> amplifiers) {
  amplifiers_ = std::move(amplifiers);

  // One that was left on is off from here.
  auto off = co_await amplifiers_.front()->letRun(false);
  if (!off || (admac::placesToMemory(parts_.dma) <= kPlace)) {
    base::logError("The speakers cannot be used.");
    co_return false;
  }
  (void)co_await pause(executor_, amplifier::kOffTime);
  usable_ = co_await setUp();
  if (usable_) {
    base::logInfo("The speakers are ready.");
    changed_();
  }
  co_return usable_;
}

base::Async<bool> Speakers::setUp() {
  auto done = co_await amplifiers_.front()->letRun(true);
  (void)co_await pause(executor_, amplifier::kStartTime);
  for (size_t i = 0; done && (i < amplifiers_.size()); ++i) {
    done = co_await amplifiers_[i]->setUp(machine_, i);
  }
  if (!done) {
    base::logError("The speakers' amplifiers could not be set up, and stay off.");
    (void)co_await amplifiers_.front()->letRun(false);
  }
  co_return done;
}

base::Async<bool> Speakers::prepare() {
  if (!usable_) {
    co_return false;
  }
  auto held = true;
  for (size_t i = 0; held && (i < amplifiers_.size()); ++i) {
    held = co_await amplifiers_[i]->holds(machine_, i);
  }

  // They forget everything without power.
  if (!held) {
    (void)co_await amplifiers_.front()->letRun(false);
    (void)co_await pause(executor_, amplifier::kOffTime);
    if (!co_await setUp()) {
      giveUp("the amplifiers do not hold what they are told");
      co_return false;
    }
  }

  // An amplifier that is on without the port's clocks turns itself off.
  startClock(parts_.clocks, kPort, rate_);
  port_.startClocks();
  clocked_ = true;
  for (auto power : {amplifier::Power::kSilent, amplifier::Power::kPlaying}) {
    for (const auto &each : amplifiers_) {
      if (!co_await each->turn(power)) {
        co_return false;
      }
    }
  }
  (void)co_await pause(executor_, amplifier::kStartTime);
  co_return !co_await failed();
}

// One that turned itself off leaves the other one of its enclosure to play alone.
base::Async<bool> Speakers::failed() {
  for (size_t i = 0; i < amplifiers_.size(); ++i) {
    auto fault = co_await amplifiers_[i]->fault();
    if (!fault.empty()) {
      giveUp(std::string(machine_.speakers[i].name) + "'s amplifier turned itself off: " + fault);
      co_return true;
    }
  }
  co_return false;
}

base::Async<bool> Speakers::off() {
  auto done = true;
  for (const auto &each : amplifiers_) {
    done = co_await each->turn(amplifier::Power::kSilent) && done;
  }
  (void)co_await pause(executor_, amplifier::kQuietTime);
  for (const auto &each : amplifiers_) {
    done = co_await each->turn(amplifier::Power::kOff) && done;
  }
  (void)co_await pause(executor_, amplifier::kOffTime);

  // What they kept is from while they played or as they stopped.
  co_return !co_await failed() && done;
}

base::Async<bool> Speakers::finish() {
  halt();
  if (late_) {
    base::logInfo("The speakers ran out of sound %llu time(s).",
                  static_cast<unsigned long long>(std::exchange(late_, 0)));
  }
  auto done = !usable_ || !clocked_ || co_await off();
  if (std::exchange(clocked_, false)) {
    port_.stopClocks();
    stopClock(parts_.clocks, kPort);
  }
  if (!done) {
    giveUp("the amplifiers could not be turned off in order");
  }
  co_return done;
}

// Both start with the same frame but for the few microseconds between the two, which the protection
// does not mind.
void Speakers::play() {
  running_ = true;
  next_ = 0;
  protection_.begin(static_cast<double>(now() - quietSince_) / 1e6);
  port_.prepare(Direction::kRecord);
  port_.prepare(Direction::kPlay);
  measurements_.start(measuredMemory_.bytes, measuredMemory_.address, kFrames, now());
  toAmplifiers_.prepare(admac::Frame::kFour);
  for (uint32_t piece = 0; piece < kPieces; ++piece) {
    fill(piece);
  }
  toAmplifiers_.start();
  port_.start(Direction::kRecord);
  port_.start(Direction::kPlay);
}

// What was given to play and not played counts as played, so that a session goes on after waking.
void Speakers::halt() {
  if (!std::exchange(running_, false)) {
    return;
  }
  port_.stop(Direction::kPlay);
  port_.stop(Direction::kRecord);
  toAmplifiers_.stop();
  measurements_.stop();
  quietSince_ = now();
  for (auto &frames : held_) {
    source_.played(std::exchange(frames, 0));
  }
}

void Speakers::fill(uint32_t piece) {
  held_[piece] = source_.take(stereo_.data(), kFrames);
  auto size = size_t{kFrames} * playBytes(machine_);
  auto *into = reinterpret_cast<int32_t *>(playMemory_.bytes + piece * size);
  protection_.play(stereo_, {into, size / sizeof(int32_t)});
  base::deviceFence();
  (void)toAmplifiers_.give(playMemory_.address + piece * size, static_cast<uint32_t>(size));
}

bool Speakers::look() {
  auto measured = fromAmplifiers_.look();
  auto played = toAmplifiers_.look();
  if (!running_) {
    return false;
  }
  if (measured.failed || played.failed) {
    base::logError("The DMA controller of the sound ports reports an error with the speakers.");
  }

  // What was measured counts before more is played.
  auto whole = true;
  base::deviceFence();
  if (measured.done) {
    measurements_.arrived(measured.done, now(), [&](const admac::Recording::Piece &piece) {
      whole = whole && !piece.lost;
      if (whole) {
        protection_.measured({reinterpret_cast<const int16_t *>(piece.bytes),
                              size_t{kFrames} * machine_.measuredChannels});
      }
    });
  }
  if (!protection_.on()) {
    giveUp(protection_.reason());
    return true;
  }

  // Once either stood still, what is measured no longer belongs to what was played.
  if (!whole || (played.done >= kPieces)) {
    halt();
    ++late_;
    play();
    return true;
  }
  for (auto pieces = played.done; pieces; --pieces) {
    auto piece = next_;
    next_ = (piece + 1) % kPieces;
    source_.played(held_[piece]);
    fill(piece);
  }
  describe(now());
  return played.done;
}

void Speakers::giveUp(const std::string &why) {
  halt();
  if (std::exchange(usable_, false)) {
    base::logError("The speakers are turned off: %s.", why.c_str());
    executor_.spawn(cut());
    changed_();
  }
}

base::Task Speakers::cut() {
  if (!co_await amplifiers_.front()->letRun(false)) {
    base::logError("The pin that turns the speakers' amplifiers off could not be driven.");
  }
}

void Speakers::describe(uint64_t now) {
  if (now - described_ < kDescribed) {
    return;
  }
  described_ = now;
  for (size_t i = 0; i < machine_.speakers.size(); ++i) {
    auto status = protection_.status(i);
    base::logDebug("%s: %.0f degrees as sent and %.0f as measured, %.2f times as loud%s.",
                   machine_.speakers[i].name, status.predicted, status.measured, status.gain,
                   status.verified ? "" : ", not verified");
  }
}
} // namespace desktop::apple_sound
