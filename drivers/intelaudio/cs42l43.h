/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Cirrus Logic CS42L43 codec on SoundWire
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <span>

#include "common.h"
#include "soundwire.h"

// The CS42L43 on a SoundWire link: the codec, which plays what the bus sends its data port 6
// through its own two speaker amplifiers and passes it to the CS35L56 amplifiers on its audio
// serial port (ASP), and sends the bus what its two digital microphones hear from its data port 1;
// and the SPI controller through which those amplifiers are reached. Its own
// interrupts come to the host as alerts on the bus. See drivers/intelaudio/README.md#the-codec.
namespace desktop::intelaudio {
class Cs42l43 : public SoundWire::Peripheral {
public:
  // The data port the speakers' samples come in through, and its two channels.
  static constexpr uint8_t kSpeakerPort = 6, kSpeakerChannels = 3;
  // The data port the microphones' samples go out through, and its two channels.
  static constexpr uint8_t kMicrophonePort = 1, kMicrophoneChannels = 3;

  // The codec is peripheral `number` on the bus, which it may wake from a clock stop.
  Cs42l43(base::Executor &executor, SoundWire &bus, uint8_t number, uint64_t id);

  // Waits for the codec to attach once the bus has started, then, unless it kept its setup since
  // last time, as a check of a register its setup changes tells, brings its MCU to where the host
  // drives the codec and sets the codec up for the speakers and the microphones. Fails for a codec
  // whose MCU firmware is unpatched, which only a firmware download Cirrus Logic does not
  // distribute would fix.
  base::Async<bool> start();

  // The codec's clocks and the speakers' serial port, then the codec's own amplifiers, as playback
  // starts; and the same in reverse as it stops.
  base::Async<bool> startSerialPort();
  base::Async<bool> startAmplifiers();
  base::Async<bool> stopAmplifiers();
  base::Async<bool> stopSerialPort();

  // The codec's clocks and the microphones, as recording starts, and off as it stops. Recording
  // and playback start and stop apart, and the clocks run while either needs them.
  base::Async<bool> startMicrophones();
  base::Async<bool> stopMicrophones();

  // A message to the SPI device on chip select `device`, 0 for the one whose select is the codec's
  // GPIO 1 and 1 for the codec's own: bytes sent, then, if `received` is not empty, bytes read
  // into it, with the select held between.
  base::Async<bool> spi(unsigned device, std::span<const uint8_t> sent,
                        std::span<uint8_t> received = {});

  uint8_t number() const { return number_; }

  base::Async<bool> attached() override;
  base::Async<bool> alert() override;

private:
  base::Async<bool> startClocks();
  base::Async<bool> stopClocks();
  base::Async<bool> attach(uint64_t patience, uint32_t after = 0);
  base::Async<bool> softReset();
  base::Async<bool> bootMcu();
  base::Async<bool> takeInterrupts();
  // Waits for every one of `bits` to be raised in `raised`, which the codec's alerts add its
  // interrupts to, and takes them from it.
  base::Async<bool> waitInterrupt(uint32_t &raised, uint32_t bits, uint64_t timeout);
  base::Async<uint32_t> read(uint32_t address) { return bus_.read32(number_, address); }
  base::Async<bool> write(uint32_t address, uint32_t value) {
    return bus_.write32(number_, address, value);
  }
  base::Async<bool> spiSend(std::span<const uint8_t> bytes);
  base::Async<bool> spiReceive(std::span<uint8_t> bytes);

  base::Executor &executor_;
  SoundWire &bus_;
  uint8_t number_;
  Events events_;
  // The PLL's and the amplifiers' interrupts the codec's alerts reported and no wait has taken.
  uint32_t pllRaised_ = 0, ampRaised_ = 0;
  // Whether the serial port and the microphones are on, either of which keeps the clocks running.
  bool serialPort_ = false, microphones_ = false;
  // Whether the codec is set up, which it is not once it was found to have reset, and whether an
  // interrupt was found raised without an alert.
  bool ready_ = false, warnedUnalerted_ = false, saidUp_ = false;
};
} // namespace desktop::intelaudio
