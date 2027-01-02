/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's speakers
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../admac/admac.h"
#include "../admac/recording.h"
#include "../registers/block.h"
#include "../registers/memory.h"
#include "../speakers/protection.h"
#include "amplifier.h"
#include "clock.h"
#include "port.h"

#include <array>
#include <base/async.h>
#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <cstdint>
#include <devicetree.rpc.h>
#include <functional>
#include <i2c.rpc.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The speakers of a Mac: an amplifier for each, the port that sends them sound and brings back what
// they measure, and the protection all of it goes through (drivers/speakers/README.md). See
// drivers/audio.md#a-macs-speakers.
namespace desktop::apple_sound {
// One amplifier. Nothing is sent to it but by setUp, holds, turn and fault.
class Amplifier {
public:
  Amplifier(base::Executor &executor, std::string name, base::Channel transport);

  const std::string &name() const { return name_; }

  // Which of the machine's speakers its node says it drives, or nothing if they do not agree.
  base::Async<std::optional<size_t>> speaker(const speakers::Machine &machine);

  // Lets the amplifiers run, or turns them off whatever they were told. They share one pin.
  base::Async<bool> letRun(bool run);

  // Tells it everything and reads that back. It stays off.
  base::Async<bool> setUp(const speakers::Machine &machine, size_t speaker);

  // Whether it still holds what the protection relies on, and is off.
  base::Async<bool> holds(const speakers::Machine &machine, size_t speaker);

  base::Async<bool> turn(amplifier::Power power);

  // Why it turned itself off since this was last asked, which is empty if it did not.
  base::Async<std::string> fault();

private:
  base::Async<bool> choose(uint8_t page);
  base::Async<std::optional<uint8_t>> read(uint8_t page, uint8_t address);
  base::Async<bool> write(uint8_t page, uint8_t address, uint8_t value);
  base::Async<bool> check(std::span<const amplifier::Setting> settings);

  base::Executor &executor_;
  std::string name_;
  base::rpc::Client transport_;
  rpc::I2cDevice::Client device_;
  std::unique_ptr<base::rpc::Client> nodeTransport_;
  std::unique_ptr<rpc::DevicetreeNode::Client> node_;
  uint8_t page_ = 0;
};

// Made once, when every amplifier is there, and never destroyed.
class Speakers {
public:
  // What they use of the sound ports: registers, which of the DMA controller's interrupts is
  // connected, and what the oscillators divide, in Hz.
  struct Parts {
    drivers::RegisterBlock &ports;
    drivers::RegisterBlock &adapters;
    drivers::RegisterBlock &dma;
    drivers::RegisterBlock &clocks;
    unsigned output;
    uint64_t hertz;
    std::function<void(uint32_t microseconds)> wait;
  };

  // Where the sound comes from: `take` fills in the next frames of stereo and answers how many of
  // them there were, and `played` is told of those once they are done with.
  struct Source {
    std::function<uint32_t(int16_t *frames, uint32_t count)> take;
    std::function<void(uint32_t frames)> played;
  };

  // `changed` is called when they can be used, and when they no longer can.
  Speakers(base::Executor &executor, const speakers::Machine &machine, const Parts &parts,
           const base::Device &device, Source source, std::function<void()> changed);

  // Turns the amplifiers off, and then sets them up. They are in the machine's order.
  base::Async<bool> start(std::vector<std::unique_ptr<Amplifier>> amplifiers);

  bool usable() const { return usable_; }

  // Turns the amplifiers on, with silence, and off.
  base::Async<bool> prepare();
  base::Async<bool> finish();

  // Starts and stops what goes through.
  void play();
  void halt();

  // Looks at what is done, after the DMA controller's interrupt. Whether anything played.
  bool look();

  // Ends their use for as long as the driver runs, with every amplifier off.
  void giveUp(const std::string &why);

private:
  static constexpr uint32_t kChannels = 2;
  static constexpr uint32_t kFrames = 192;
  static constexpr uint32_t kPieces = 3;

  base::Async<bool> setUp();
  base::Async<bool> off();

  // Whether an amplifier turned itself off, after which they are not used any more.
  base::Async<bool> failed();
  void fill(uint32_t piece);

  base::Task cut();
  void describe(uint64_t now);

  base::Executor &executor_;
  const speakers::Machine &machine_;
  Parts parts_;
  Source source_;
  std::function<void()> changed_;
  Division rate_;
  Port port_;
  admac::Channel toAmplifiers_;
  admac::Channel fromAmplifiers_;
  admac::Recording measurements_;
  drivers::Memory playMemory_;
  drivers::Memory measuredMemory_;
  speakers::Protection protection_;
  std::vector<std::unique_ptr<Amplifier>> amplifiers_;

  bool usable_ = false;
  bool clocked_ = false;
  bool running_ = false;

  // When the coils last got anything, and when that was last logged, in microseconds.
  uint64_t quietSince_;
  uint64_t described_ = 0;

  // The piece that is done with next, how many frames of the source's each holds, and one's.
  uint32_t next_ = 0;
  std::array<uint32_t, kPieces> held_{};
  std::array<int16_t, size_t{kFrames} * kChannels> stereo_{};
  uint64_t late_ = 0;
};
} // namespace desktop::apple_sound
