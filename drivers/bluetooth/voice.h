/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound for a headset's call
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "hfp.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace desktop::bluetooth {
// Turns what plays here into the bytes a voice link carries, and those it brings into what the
// microphone hears, in one codec. With CVSD the controller has the codec, and the link carries
// samples at 8 kHz; with mSBC it carries the codec's frames, each in a packet that numbers it. The
// link is a stream of bytes: its packets need not match the codec's. It has no channel and no
// clock, so the build machine tests it. See drivers/bluetooth.md#a-headsets-microphone.
class Voice {
public:
  // The rate the microphone is heard at in either codec, and that of what plays.
  static constexpr uint32_t kRate = 16000, kPlayedRate = 48000;
  // Takes mono samples at kRate.
  using Heard = std::function<void(std::span<const int16_t>)>;

  static std::unique_ptr<Voice> create(hfp::Codec codec);
  virtual ~Voice() = default;
  Voice(const Voice &) = delete;
  Voice &operator=(const Voice &) = delete;

  // Takes interleaved stereo samples at kPlayedRate, to be sent.
  virtual void play(std::span<const int16_t> samples) = 0;
  // How long what was taken and not sent lasts, in frames at kPlayedRate.
  virtual uint32_t queued() const = 0;
  // Fills `bytes` with the next the link carries: what was taken, and then silence.
  virtual void send(std::span<uint8_t> bytes) = 0;

  // Takes bytes the link brought, or as many that it lost, and gives what is heard of them.
  virtual void receive(std::span<const uint8_t> bytes, const Heard &heard) = 0;
  virtual void lost(size_t count, const Heard &heard) = 0;

  // How many bytes the link carries each way in a second.
  virtual uint32_t bytesPerSecond() const = 0;

protected:
  Voice() = default;
};
} // namespace desktop::bluetooth
