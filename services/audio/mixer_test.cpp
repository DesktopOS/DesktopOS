#include "mixer.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
using desktop::audio::render;
using desktop::audio::Source;
void require(bool okay, const char *message) {
  if (!okay) {
    fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}
std::vector<uint8_t> pcm(std::initializer_list<int16_t> samples) {
  std::vector<uint8_t> bytes;
  for (auto sample : samples) {
    auto value = static_cast<uint16_t>(sample);
    bytes.push_back(static_cast<uint8_t>(value));
    bytes.push_back(static_cast<uint8_t>(value >> 8));
  }
  return bytes;
}
int sample(std::span<const uint8_t> bytes, size_t index) {
  auto value = int(bytes[index * 2]) | (int(bytes[index * 2 + 1]) << 8);
  return value >= 32768 ? value - 65536 : value;
}
} // namespace
int main() {
  std::array<uint8_t, 16> output{};
  render({}, output, 48000);
  require(output == std::array<uint8_t, 16>{}, "silence without sources");

  auto left = pcm({30000, -30000, 30000, -30000});
  auto right = pcm({30000, -30000, 30000, -30000});
  auto cancel = pcm({-30000, 30000, -30000, 30000});
  Source a(48000, 2), b(48000, 2), c(48000, 2);
  a.enqueue({left.data(), 2, 7});
  b.enqueue({right.data(), 2, 8});
  c.enqueue({cancel.data(), 2, 9});
  std::array<Source *, 3> sources{&a, &b, &c};
  render(sources, output, 48000);
  require(sample(output, 0) == 30000 && sample(output, 1) == -30000,
          "clipping must follow summation, with signed stereo decoding");
  require(sample(output, 4) == 0 && a.completed == std::vector<uint32_t>{7},
          "exhaustion returns exactly its buffer and fills silence");
  a.enqueue({left.data(), 2, 10});
  b.enqueue({right.data(), 2, 11});
  render(std::span(sources).first(2), output, 48000);
  require(sample(output, 0) == 32767 && sample(output, 1) == -32768,
          "positive and negative saturation");

  // Master attenuation follows summation, so two loud streams can be turned down before clipping.
  a.enqueue({left.data(), 2, 12});
  b.enqueue({right.data(), 2, 13});
  render(std::span(sources).first(2), output, 48000, 32768);
  require(sample(output, 0) == 30000 && sample(output, 1) == -30000,
          "master gain applies before saturation");
  a.enqueue({left.data(), 2, 14});
  render(std::span(sources).first(1), output, 48000, 0);
  require(output == std::array<uint8_t, 16>{} && a.empty(), "master mute still consumes input");

  auto ramp = pcm({-12000, 0, 12000, 24000});
  Source mono(24000, 1);
  mono.gain(32768);
  mono.enqueue({ramp.data(), 4, 1});
  std::array<Source *, 1> one{&mono};
  render(one, output, 48000);
  require(sample(output, 0) == -6000 && sample(output, 1) == -6000 && sample(output, 2) == -3000 &&
              sample(output, 4) == 0 && sample(output, 6) == 3000,
          "mono duplication, gain and signed linear interpolation");
  require(mono.completed.empty(), "partial input remains leased");
  mono.gain(0);
  render(one, output, 48000);
  require(output == std::array<uint8_t, 16>{} && mono.completed == std::vector<uint32_t>{1},
          "muting still consumes input");

  // Packet and output-period boundaries must not change rational resampling when input is queued.
  auto input = pcm({-20000, -10000, 0, 10000, 20000, 30000});
  for (uint32_t rate : {11025u, 44100u, 96000u, 192000u}) {
    Source whole(rate, 1), split(rate, 1);
    whole.enqueue({input.data(), 6, 1});
    split.enqueue({input.data(), 2, 2});
    split.enqueue({input.data() + 4, 4, 3});
    std::array<uint8_t, 128> contiguous{}, pieces{};
    std::array<Source *, 1> wholeSource{&whole}, splitSource{&split};
    render(wholeSource, contiguous, 48000);
    for (size_t offset = 0; offset < pieces.size(); offset += 4)
      render(splitSource, std::span(pieces).subspan(offset, 4), 48000);
    require(contiguous == pieces, "resampling is independent of packet and period boundaries");
    require(whole.empty() && split.empty() && split.completed == std::vector<uint32_t>({2, 3}),
            "downsampling consumes skipped input and preserves completion order");
  }
  mono.enqueue({ramp.data(), 4, 4});
  mono.clear();
  require(mono.empty() && mono.completed.empty(), "stop discards pending input");
  puts("Audio mixer tests passed.");
}
