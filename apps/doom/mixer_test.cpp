#include "mixer.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace {
using desktop::doom::Mixer;
using desktop::doom::Sample;
void require(bool okay, const char *message) {
  if (!okay) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}
std::vector<uint8_t> lump(uint32_t rate, const std::vector<uint8_t> &samples) {
  uint32_t length = samples.size() + 32;
  std::vector<uint8_t> bytes{3,
                             0,
                             uint8_t(rate),
                             uint8_t(rate >> 8),
                             uint8_t(length),
                             uint8_t(length >> 8),
                             uint8_t(length >> 16),
                             uint8_t(length >> 24)};
  bytes.insert(bytes.end(), 16, 17);
  bytes.insert(bytes.end(), samples.begin(), samples.end());
  bytes.insert(bytes.end(), 16, 239);
  return bytes;
}
int value(const std::vector<uint8_t> &bytes, size_t index) {
  int sample = int(bytes[index * 2]) | (int(bytes[index * 2 + 1]) << 8);
  return sample >= 32768 ? sample - 65536 : sample;
}
std::vector<uint8_t> render(Mixer &mixer, uint32_t frames) {
  std::vector<uint8_t> output(frames * 4, 0xff);
  mixer.render(output.data(), frames);
  return output;
}
} // namespace

int main() {
  std::vector<uint8_t> waveform(17, 128);
  waveform[0] = 0;
  waveform[1] = 255;
  auto data = lump(11025, waveform);
  auto sample = Sample::decode(data);
  require(sample && sample->rate == 11025 && sample->pcm == waveform,
          "DMX decoding trims padding and keeps unsigned PCM");
  require(!Sample::decode(std::span(data).first(7)), "short header rejected");
  require(!Sample::decode(std::span(data).first(data.size() - 1)), "truncated samples rejected");
  auto invalid = data;
  invalid[0] = 1;
  require(!Sample::decode(invalid), "non-DMX format rejected");
  invalid = data;
  invalid[2] = invalid[3] = 0;
  require(!Sample::decode(invalid), "zero sample rate rejected");
  invalid = data;
  std::fill(invalid.begin() + 4, invalid.begin() + 8, 255);
  require(!Sample::decode(invalid), "oversized declared length rejected without overflow");
  require(!Sample::decode(lump(11025, std::vector<uint8_t>(16))), "DMX minimum length enforced");

  Mixer mixer;
  mixer.setRate(11025);
  require(render(mixer, 2) == std::vector<uint8_t>(8), "no channels produce silence");
  require(mixer.start(sample, -1, 127, 0) == -1 && mixer.start(sample, 16, 127, 0) == -1,
          "invalid channels rejected");
  require(mixer.start(sample, 0, 127, 0) == 0 && mixer.playing(0),
          "sound starts on engine channel");
  auto output = render(mixer, 2);
  require(value(output, 0) == -32768 * 254 / 255 && value(output, 1) == 0 &&
              value(output, 2) == 32512 * 254 / 255,
          "unsigned conversion, little-endian signed output and hard-left panning");
  require(mixer.playing(0), "partial sound remains active");
  render(mixer, 15);
  require(!mixer.playing(0) && render(mixer, 1) == std::vector<uint8_t>(4),
          "completion releases channel and tail is silent");

  mixer.start(sample, 0, 127, 254);
  output = render(mixer, 1);
  require(value(output, 0) == 0 && value(output, 1) < -32000, "hard-right panning");
  mixer.start(sample, 0, 127, 127);
  output = render(mixer, 1);
  require(value(output, 0) == value(output, 1) && value(output, 0) == -32768 * 127 / 255,
          "center panning splits gain equally");
  mixer.params(0, 0, 0);
  require(render(mixer, 1) == std::vector<uint8_t>(4) && mixer.playing(0),
          "volume changes apply immediately while muted sounds advance");
  mixer.start(sample, 0, 127, 0);
  require(value(render(mixer, 1), 0) < 0, "replacement restarts from first sample");
  mixer.stop(0);
  require(!mixer.playing(0), "stop releases channel");

  auto positive = Sample::decode(lump(11025, std::vector<uint8_t>(17, 255)));
  auto negative = Sample::decode(lump(11025, std::vector<uint8_t>(17, 0)));
  mixer.start(positive, 0, 127, 0);
  mixer.start(positive, 1, 127, 0);
  mixer.start(negative, 2, 127, 0);
  require(value(render(mixer, 1), 0) == 2 * (32512 * 254 / 255) + (-32768 * 254 / 255),
          "all channels sum before clipping");
  mixer.stop(2);
  require(value(render(mixer, 1), 0) == 32767, "positive saturation");
  mixer.start(negative, 0, 127, 0);
  mixer.start(negative, 1, 127, 0);
  require(value(render(mixer, 1), 0) == -32768, "negative saturation");
  mixer.clear();

  // A ramp at half output rate has an exact midpoint between its first two source samples.
  auto ramp = Sample::decode(lump(24000, {128, 132, 136, 140, 144, 148, 152, 156, 160, 164, 168,
                                          172, 176, 180, 184, 188, 192}));
  mixer.setRate(48000);
  mixer.start(ramp, 0, 127, 0);
  output = render(mixer, 3);
  require(value(output, 0) == 0 && value(output, 2) == 512 * 254 / 255 &&
              value(output, 4) == 1024 * 254 / 255,
          "linear interpolation follows fractional source position");
  auto descending = Sample::decode(
      lump(24000, {132, 128, 124, 120, 116, 112, 108, 104, 100, 96, 92, 88, 84, 80, 76, 72, 68}));
  mixer.start(descending, 0, 127, 0);
  output = render(mixer, 5);
  require(value(output, 2) == 512 * 254 / 255 && value(output, 4) == 0 &&
              value(output, 6) == -512 * 254 / 255,
          "descending interpolation keeps signed slopes across zero");

  for (uint32_t rate : {8000, 44100, 48000, 96000}) {
    Mixer whole, split;
    whole.setRate(rate);
    split.setRate(rate);
    whole.start(sample, 0, 91, 35);
    split.start(sample, 0, 91, 35);
    auto expected = render(whole, 250);
    std::vector<uint8_t> actual;
    for (auto count : {1u, 17u, 2u, 100u, 130u}) {
      auto packet = render(split, count);
      actual.insert(actual.end(), packet.begin(), packet.end());
    }
    require(actual == expected && !whole.playing(0) && !split.playing(0),
            "rational resampling and completion are independent of packet boundaries");
  }
  std::puts("Doom PCM mixing passed.");
}
