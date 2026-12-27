/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#pragma once
#include <array>
#include <audio/volume.h>
#include <cstdint>
#include <deque>
#include <span>
#include <vector>

namespace desktop::audio {

// Submitted input is borrowed until its packet appears in completed; subsequent filtering uses
// private history. Only the executor thread touches this state; the service releases shared input
// leases after rendering a period.
class Source {
public:
  struct Packet {
    const uint8_t *samples;
    uint32_t frames;
    uint32_t buffer;
  };
  // Rates are fixed for the configuration. Filter allocation/design happens here, never in mix.
  Source(uint32_t rate, uint32_t channels, uint32_t outputRate);
  void enqueue(Packet packet) { packets_.push_back(packet); }
  // Includes the filter's pending output after all input leases have completed.
  bool empty() const { return packets_.empty() && remaining_ == 0; }
  void gain(uint32_t gain) { gain_ = gain; }
  // Mixes into output at `outputRate` from now on, as when output moves to a device at another
  // rate. Queued input and gain stay; the filter starts again with no history.
  void retarget(uint32_t outputRate);
  void clear();
  void mix(std::span<int64_t> stereo);
  // How many frames mix can give of the input queued, before it would run out and pad with silence.
  uint32_t available() const;
  // Whether the last mix added anything but silence, after this source's gain.
  bool sounded() const { return sounded_; }
  // The packets the last mix finished with, and how many of its frames it had given by then.
  struct Completed {
    uint32_t buffer, frame;
    bool operator==(const Completed &) const = default;
  };
  std::vector<Completed> completed;

private:
  int32_t sample(const Packet &packet, uint32_t frame, uint32_t channel) const;
  // Both take which of the period's frames is being made.
  std::array<int32_t, 2> read(uint32_t frame);
  void push(uint32_t frame);
  std::deque<Packet> packets_;
  uint32_t rate_, channels_, outputRate_, gain_ = 65536;
  uint32_t cursor_ = 0;
  bool sounded_ = false;
  uint64_t phase_ = 0;
  uint32_t advance_ = 1, remaining_ = 0, phases_ = 0;
  size_t taps_ = 0, head_ = 0;
  // Duplicated ring storage makes each convolution contiguous without per-tap wrap arithmetic.
  std::vector<std::array<int32_t, 2>> history_;
  std::vector<int32_t> coefficients_;
};

// Accumulate all sources before applying master gain and saturating, so stream order does not
// affect clipping. True if the period holds anything but silence, which a master gain of zero
// never does.
bool render(std::span<Source *> sources, std::span<uint8_t> stereo, uint32_t masterGain = 65536);
} // namespace desktop::audio
