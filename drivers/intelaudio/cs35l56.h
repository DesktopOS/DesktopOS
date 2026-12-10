/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Cirrus Logic CS35L56 speaker amplifier on SPI
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <span>
#include <string>

#include "cirrusdsp.h"
#include "cs42l43.h"

// A CS35L56 reached over the CS42L43's SPI controller, playing what the codec's audio serial port
// sends it. It plays only once its HALO DSP runs Cirrus Logic's firmware with the tuning for its
// speaker and the factory calibration of that speaker. See
// drivers/intelaudio/README.md#the-amplifiers.
namespace desktop::intelaudio {
class Cs35l56 {
public:
  // `device` is the amplifier's chip select on the codec's controller; `slot` its place, 0 for the
  // left speaker and 1 for the right, which picks the serial port output it answers on.
  Cs35l56(base::Executor &executor, Cs42l43 &codec, unsigned device, unsigned slot,
          std::string name)
      : executor_(executor), codec_(codec), device_(device), slot_(slot), name_(std::move(name)) {}

  // Downloads the firmware and the tuning, resets the amplifier into them, and gives it its
  // calibration, the entry for it in `calibrations` (CirrusSmartAmpCalibrationData). Fails for a
  // part other than an unsecured revision B2, which these files are for, and without a calibration.
  base::Async<bool> boot(const halo::Firmware &firmware, std::span<const uint8_t> tuning,
                         std::span<const uint8_t> calibrations);

  base::Async<bool> play();
  base::Async<bool> pause();

  // Its volume, in quarter decibels from -400 (-100 dB) to 0, which its firmware applies to what
  // it plays and to what it sends back to the codec's amplifiers. Kept while it hibernates, and set
  // as it wakes.
  base::Async<bool> setVolume(int quarters);

  // Lets the amplifier hibernate once its firmware has gone idle, as Linux's runtime suspend does.
  // Nothing may reach it after this but wake.
  base::Async<bool> hibernate();
  // Wakes it from hibernation, or checks it after the machine slept, and sets its registers again
  // if they reset: false when it lost its firmware meanwhile, and then boot must download it
  // again. A booted amplifier is awake.
  base::Async<bool> wake();
  bool hibernating() const { return hibernating_; }

  const std::string &name() const { return name_; }

private:
  base::Async<uint32_t> read(uint32_t address);
  base::Async<bool> readBlock(uint32_t address, std::span<uint8_t> bytes);
  base::Async<bool> write(uint32_t address, uint32_t value);
  base::Async<bool> writeBlock(uint32_t address, std::span<const uint8_t> bytes);
  base::Async<bool> mailbox(uint32_t command);
  base::Async<bool> waitFor(uint32_t address, uint32_t mask, uint32_t value, uint64_t poll,
                            uint64_t timeout, const char *failure);
  base::Async<bool> start();
  base::Async<bool> setRegisters();
  base::Async<bool> setPort();
  base::Async<bool> waitForFirmware();
  base::Async<bool> systemReset();
  base::Async<bool> readAlgorithms(halo::Algorithms &algorithms);

  base::Executor &executor_;
  Cs42l43 &codec_;
  unsigned device_, slot_;
  std::string name_;
  uint64_t uid_ = 0;
  uint32_t protection_ = 0, version_ = 0;
  int volume_ = 0;
  bool secured_ = false, hibernating_ = false, saidKept_ = false;
};
} // namespace desktop::intelaudio
