/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sound for a Bluetooth audio stream
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "avdtp.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace desktop::bluetooth {
// Turns stereo samples at avdtp::kRate into the RTP packets of a stream, in the codec it was
// configured for. It has no channel and no clock, so the build machine tests it against decoders.
class Encoder {
public:
  using Send = std::function<void(avdtp::Bytes)>;

  // For packets of `most` bytes at most, or null if those hold no frame or the codec does not
  // start.
  static std::unique_ptr<Encoder> create(const avdtp::Format &format, size_t most);
  virtual ~Encoder() = default;
  Encoder(const Encoder &) = delete;
  Encoder &operator=(const Encoder &) = delete;

  // Takes interleaved samples, and sends each packet they fill.
  void encode(std::span<const int16_t> samples, const Send &send);

  // Sends what it holds of the samples it took, followed by silence, and starts over.
  void finish(const Send &send);

  // Starts over without what it holds. The packets' numbers and times go on.
  void reset();

  // The samples each packet carries.
  virtual unsigned packetFrames() const = 0;

  // How many samples later than it was given one a decoder gives it back, as the codec works.
  virtual unsigned delay() const = 0;

  // The codec and its settings, for the log.
  virtual std::string describe() const = 0;

protected:
  explicit Encoder(unsigned frameSamples) : block_(size_t{2} * frameSamples) {}

  // Encodes a whole frame, sending the packet it completes.
  virtual void add(std::span<const int16_t> block, const Send &send) = 0;
  // Sends the packet that is not full yet.
  virtual void flush(const Send &send) = 0;
  // Forgets the sound so far.
  virtual void clear() = 0;

  avdtp::Rtp rtp_;

private:
  // The samples short of the next frame, and how much of it they fill.
  std::vector<int16_t> block_;
  size_t filled_ = 0;
  bool fresh_ = true;
};
} // namespace desktop::bluetooth
