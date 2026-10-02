/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 **********************************************************/
#pragma once
#include <cstdint>
#include <deque>
#include <span>
#include <vector>

namespace desktop::audio {

// Input storage belongs to the caller until its packet appears in completed. Only the executor
// thread touches this state; the service releases shared input leases after rendering a period.
class Source {
public:
  struct Packet {
    const uint8_t *samples;
    uint32_t frames;
    uint32_t buffer;
  };
  Source(uint32_t rate, uint32_t channels) : rate_(rate), channels_(channels) {
    completed.reserve(8);
  }
  void enqueue(Packet packet) { packets_.push_back(packet); }
  bool empty() const { return packets_.empty(); }
  void gain(uint32_t gain) { gain_ = gain; }
  void clear();
  void mix(std::span<int64_t> stereo, uint32_t outputRate);
  std::vector<uint32_t> completed;

private:
  int32_t sample(const Packet &packet, uint32_t frame, uint32_t channel) const;
  std::deque<Packet> packets_;
  uint32_t rate_, channels_, gain_ = 65536;
  uint32_t cursor_ = 0;
  uint64_t phase_ = 0;
};

// Accumulate all sources before applying master gain and saturating, so stream order does not
// affect clipping.
void render(std::span<Source *> sources, std::span<uint8_t> stereo, uint32_t outputRate,
            uint32_t masterGain = 65536);
} // namespace desktop::audio
