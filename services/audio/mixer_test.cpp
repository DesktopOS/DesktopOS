#include "mixer.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <numbers>
#include <vector>

namespace {
using desktop::audio::gainOf;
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
std::vector<uint8_t> tone(uint32_t rate, double frequency, size_t frames, uint32_t channels = 1) {
  std::vector<uint8_t> bytes(frames * channels * 2);
  for (size_t frame = 0; frame < frames; ++frame) {
    auto value = static_cast<uint16_t>(static_cast<int16_t>(
        std::lround(16000 * std::sin(2 * std::numbers::pi * frequency * frame / rate))));
    // Stereo quality checks use a silent right channel to expose channel cross-talk.
    bytes[frame * channels * 2] = static_cast<uint8_t>(value);
    bytes[frame * channels * 2 + 1] = static_cast<uint8_t>(value >> 8);
  }
  return bytes;
}
std::vector<uint8_t> capture(Source &source, size_t frames) {
  std::vector<uint8_t> bytes(frames * 4);
  std::array<Source *, 1> sources{&source};
  for (size_t offset = 0; offset < bytes.size(); offset += 4096)
    render(sources,
           std::span(bytes).subspan(offset, std::min<size_t>(4096, bytes.size() - offset)));
  return bytes;
}
// The buffers `source` has finished with.
std::vector<uint32_t> buffers(const Source &source) {
  std::vector<uint32_t> finished;
  for (const auto &each : source.completed)
    finished.push_back(each.buffer);
  return finished;
}
double amplitude(std::span<const uint8_t> bytes, uint32_t rate, double frequency) {
  // Discard startup/transient output and fit sine/cosine at the frequency of interest.
  constexpr size_t start = 2048;
  auto frames = bytes.size() / 4;
  double sine = 0, cosine = 0;
  for (size_t frame = start; frame < frames; ++frame) {
    auto angle = 2 * std::numbers::pi * frequency * frame / rate;
    sine += sample(bytes, frame * 2) * std::sin(angle);
    cosine += sample(bytes, frame * 2) * std::cos(angle);
  }
  return 2 * std::hypot(sine, cosine) / (frames - start);
}
void quality() {
  for (auto rates :
       {std::array{8000u, 48000u}, std::array{11025u, 48000u}, std::array{44100u, 48000u},
        std::array{48000u, 44100u}, std::array{96000u, 48000u}, std::array{192000u, 48000u},
        std::array{192000u, 8000u}, std::array{8000u, 192000u}, std::array{8001u, 192000u},
        std::array{192000u, 8001u}}) {
    auto [inputRate, outputRate] = rates;
    auto lower = std::min(inputRate, outputRate);
    // An integer number of cycles in the measurement interval avoids spectral leakage.
    constexpr size_t outputFrames = 8192, measuredFrames = outputFrames - 2048;
    auto bin = [&](double frequency) {
      return std::round(frequency * measuredFrames / outputRate) * outputRate / measuredFrames;
    };
    auto inputFrames = outputFrames * size_t{inputRate} / outputRate + 2048;
    for (double frequency : {bin(1000), bin(.375 * lower)}) {
      auto input = tone(inputRate, frequency, inputFrames, 2);
      Source source(inputRate, 2, outputRate);
      source.enqueue({input.data(), static_cast<uint32_t>(inputFrames), 0});
      auto output = capture(source, outputFrames);
      auto level = amplitude(output, outputRate, frequency);
      require(std::abs(level / 16000 - 1) < .005, "passband amplitude error below 0.5%");
      for (size_t frame = 0; frame < outputFrames; ++frame)
        require(sample(output, frame * 2 + 1) == 0, "resampling preserves stereo separation");
    }
    if (inputRate > outputRate) {
      for (double frequency : {bin(.51 * outputRate), bin(.75 * outputRate)}) {
        if (frequency >= .5 * inputRate)
          continue;
        auto input = tone(inputRate, frequency, inputFrames);
        Source source(inputRate, 1, outputRate);
        source.enqueue({input.data(), static_cast<uint32_t>(inputFrames), 0});
        auto output = capture(source, outputFrames);
        double energy = 0;
        for (size_t frame = 2048; frame < outputFrames; ++frame) {
          auto value = sample(output, frame * 2);
          energy += double(value) * value;
        }
        require(std::sqrt(energy / measuredFrames) < 16000 / std::sqrt(2.) * .001,
                "downsampling stopband suppression exceeds 60 dB");
      }
    } else if (inputRate <= outputRate / 2) {
      auto frequency = bin(1000);
      auto input = tone(inputRate, frequency, inputFrames);
      Source source(inputRate, 1, outputRate);
      source.enqueue({input.data(), static_cast<uint32_t>(inputFrames), 0});
      auto output = capture(source, outputFrames);
      require(amplitude(output, outputRate, inputRate - frequency) < 16,
              "upsampling suppresses the first spectral image by 60 dB");
    }
  }
}
void benchmark() {
  // Design/allocation is excluded. Render one second in device-sized periods with 32 streams.
  for (uint32_t rate : {48000u, 44100u, 96000u, 192000u}) {
    auto input = tone(rate, 1000, rate, 2);
    std::vector<std::unique_ptr<Source>> owned;
    std::array<Source *, 32> sources{};
    for (auto &source : sources) {
      owned.push_back(std::make_unique<Source>(rate, 2, 48000));
      source = owned.back().get();
      source->enqueue({input.data(), rate, 0});
    }
    std::array<uint8_t, 4096> output{};
    auto start = std::chrono::steady_clock::now();
    for (size_t frame = 0; frame < 48000; frame += 1024)
      render(sources, std::span(output).first(std::min<size_t>(1024, 48000 - frame) * 4));
    auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    printf("32 stereo streams %u -> 48000: %.3f s elapsed per second of audio\n", rate, elapsed);
  }
}
void streaming() {
  auto input = tone(44100, 1700, 300);
  auto original = input;
  Source whole(44100, 1, 48000), incremental(44100, 1, 48000);
  whole.enqueue({original.data(), 300, 0});
  auto expected = capture(whole, 512);
  std::vector<uint8_t> actual(expected.size());
  std::array<Source *, 1> sources{&incremental};
  size_t next = 0;
  auto enqueue = [&]() {
    // Single-frame leases exercise completion before the delayed signal reaches the output.
    incremental.enqueue({input.data() + next * 2, 1, static_cast<uint32_t>(next)});
    ++next;
  };
  enqueue();
  for (size_t offset = 0; offset < actual.size(); offset += 4) {
    render(sources, std::span(actual).subspan(offset, 4));
    for (auto [buffer, frame] : incremental.completed) {
      input[buffer * 2] = input[buffer * 2 + 1] = 0xff;
      if (next < 300)
        enqueue();
    }
    incremental.completed.clear();
  }
  require(actual == expected && incremental.empty(),
          "incremental single-frame submissions survive immediate input reuse without lookahead");

  auto pulse = pcm({16000});
  Source reference(24000, 1, 48000), interrupted(24000, 1, 48000);
  auto withGap = pcm({16000, 0, 0, 0, 16000});
  reference.enqueue({withGap.data(), 5, 0});
  auto continuous = capture(reference, 256);
  interrupted.enqueue({pulse.data(), 1, 0});
  auto beforeGap = capture(interrupted, 8);
  require(buffers(interrupted) == std::vector<uint32_t>{0} && !interrupted.empty(),
          "lease completion does not exhaust delayed output");
  interrupted.enqueue({pulse.data(), 1, 1});
  auto afterGap = capture(interrupted, 248);
  beforeGap.insert(beforeGap.end(), afterGap.begin(), afterGap.end());
  require(beforeGap == continuous && interrupted.empty(),
          "resuming during a tail preserves phase and inserts silence at the input rate");
  interrupted.enqueue({pulse.data(), 1, 2});
  auto restarted = capture(interrupted, 256);
  Source fresh(24000, 1, 48000);
  fresh.enqueue({pulse.data(), 1, 0});
  require(restarted == capture(fresh, 256), "exhausted tails reset phase and history");
  interrupted.enqueue({pulse.data(), 1, 3});
  capture(interrupted, 1);
  interrupted.clear();
  require(interrupted.empty() && interrupted.completed.empty() &&
              capture(interrupted, 256) == std::vector<uint8_t>(256 * 4),
          "stop discards private history and the entire filter tail");
  interrupted.enqueue({pulse.data(), 1, 4});
  fresh.enqueue({pulse.data(), 1, 1});
  require(capture(interrupted, 256) == capture(fresh, 256),
          "clear starts a fresh resampling interval");

  // A tail may span several periods even after a one-frame lease has completed.
  Source slow(8000, 1, 192000);
  slow.enqueue({pulse.data(), 1, 0});
  auto first = capture(slow, 1024);
  require(buffers(slow) == std::vector<uint32_t>{0} && !slow.empty(),
          "pending output survives an output-period boundary without an input lease");
  auto tail = capture(slow, 1024);
  require(slow.empty() &&
              std::any_of(tail.begin(), tail.end(), [](uint8_t byte) { return byte != 0; }),
          "final output period contains a finite audible filter tail");

  // Output moving to a device at another rate keeps the input queued and the stream's gain, and
  // resamples it as a source made for that rate would.
  auto moved = tone(44100, 1000, 600);
  Source switched(44100, 1, 44100), direct(44100, 1, 48000);
  switched.gain(32768);
  direct.gain(32768);
  switched.enqueue({moved.data(), 300, 0});
  switched.enqueue({moved.data() + 600, 300, 1});
  capture(switched, 300);
  require(buffers(switched) == std::vector<uint32_t>{0}, "the first packet played at 44.1 kHz");
  switched.completed.clear();
  switched.retarget(48000);
  direct.enqueue({moved.data() + 600, 300, 1});
  require(capture(switched, 512) == capture(direct, 512) &&
              buffers(switched) == std::vector<uint32_t>{1},
          "a retargeted source resamples its queued input with its gain at the new rate");
}
} // namespace
int main(int argc, char **argv) {
  if (argc == 2 && std::strcmp(argv[1], "--benchmark") == 0) {
    benchmark();
    return 0;
  }
  std::array<uint8_t, 16> output{};
  require(!render({}, output), "no sources play silence");
  require(output == std::array<uint8_t, 16>{}, "silence without sources");
  {
    auto zeros = pcm({0, 0, 0, 0});
    auto tone = pcm({1000, -1000, 1000, -1000});
    Source quiet(48000, 2, 48000), loud(48000, 2, 48000);
    quiet.enqueue({zeros.data(), 2, 1});
    loud.enqueue({tone.data(), 2, 2});
    std::array<Source *, 2> both{&quiet, &loud};
    require(render(both, output) && !quiet.sounded() && loud.sounded(),
            "a period with sound in it is audible, and says which source sounded");
    loud.enqueue({tone.data(), 2, 3});
    require(!render(std::span(both).last(1), output, 0) && loud.sounded(),
            "a master gain of zero plays silence whatever the sources hold");
    loud.gain(0);
    loud.enqueue({tone.data(), 2, 4});
    require(!render(std::span(both).last(1), output) && !loud.sounded(),
            "a source at no gain does not sound");
  }

  auto left = pcm({30000, -30000, 30000, -30000});
  auto right = pcm({30000, -30000, 30000, -30000});
  auto cancel = pcm({-30000, 30000, -30000, 30000});
  Source a(48000, 2, 48000), b(48000, 2, 48000), c(48000, 2, 48000);
  a.enqueue({left.data(), 2, 7});
  b.enqueue({right.data(), 2, 8});
  c.enqueue({cancel.data(), 2, 9});
  std::array<Source *, 3> sources{&a, &b, &c};
  render(sources, output);
  require(sample(output, 0) == 30000 && sample(output, 1) == -30000,
          "clipping must follow summation, with signed stereo decoding");
  require(sample(output, 4) == 0 && buffers(a) == std::vector<uint32_t>{7},
          "exhaustion returns exactly its buffer and fills silence");
  a.enqueue({left.data(), 2, 10});
  b.enqueue({right.data(), 2, 11});
  render(std::span(sources).first(2), output);
  require(sample(output, 0) == 32767 && sample(output, 1) == -32768,
          "positive and negative saturation");

  // Master attenuation follows summation, so two loud streams can be turned down before clipping.
  a.enqueue({left.data(), 2, 12});
  b.enqueue({right.data(), 2, 13});
  render(std::span(sources).first(2), output, 32768);
  require(sample(output, 0) == 30000 && sample(output, 1) == -30000,
          "master gain applies before saturation");
  a.enqueue({left.data(), 2, 14});
  render(std::span(sources).first(1), output, 0);
  require(output == std::array<uint8_t, 16>{} && a.empty(), "master mute still consumes input");
  require(gainOf(0) == 0 && gainOf(-1) == 0 && gainOf(100) == 65536 && gainOf(150) == 65536,
          "volume ends are silence and unity");
  // Each step of 10 is the same ratio, 5 dB, wherever it is on the scale.
  for (double percent = 20; percent <= 100; percent += 10) {
    auto ratio = double(gainOf(percent)) / gainOf(percent - 10);
    require(std::abs(20 * std::log10(ratio) - 5) < 0.05, "volume steps are even in decibels");
  }

  auto ramp = pcm({-12000, 0, 12000, 24000});
  Source mono(24000, 1, 48000);
  mono.gain(32768);
  mono.enqueue({ramp.data(), 4, 1});
  std::array<Source *, 1> one{&mono};
  render(one, output);
  require(mono.completed.empty(), "partial input remains leased");
  mono.gain(0);
  render(one, output);
  require(output == std::array<uint8_t, 16>{} && buffers(mono) == std::vector<uint32_t>{1},
          "muting still consumes input");
  require(!mono.empty(), "completed leases can still have pending filter output");
  require(capture(mono, 256) == std::vector<uint8_t>(256 * 4) && mono.empty(),
          "mute consumes a finite filter tail");

  auto dc = pcm({12000});
  std::vector<uint8_t> constant;
  for (size_t frame = 0; frame < 256; ++frame)
    constant.insert(constant.end(), dc.begin(), dc.end());
  mono.gain(32768);
  mono.enqueue({constant.data(), 256, 5});
  auto steady = capture(mono, 256);
  for (size_t frame = 128; frame < 256; ++frame)
    require(sample(steady, frame * 2) == 6000 && sample(steady, frame * 2 + 1) == 6000,
            "unity DC, mono duplication and stream gain");
  mono.clear();

  // Packet and output-period boundaries must not change rational resampling when input is queued.
  auto input = pcm({-20000, -10000, 0, 10000, 20000, 30000});
  for (uint32_t rate : {11025u, 44100u, 96000u, 192000u}) {
    Source whole(rate, 1, 48000), split(rate, 1, 48000);
    whole.enqueue({input.data(), 6, 1});
    split.enqueue({input.data(), 2, 2});
    split.enqueue({input.data() + 4, 4, 3});
    std::array<uint8_t, 2048> contiguous{}, pieces{};
    std::array<Source *, 1> wholeSource{&whole}, splitSource{&split};
    render(wholeSource, contiguous);
    for (size_t offset = 0; offset < pieces.size(); offset += 4)
      render(splitSource, std::span(pieces).subspan(offset, 4));
    require(contiguous == pieces, "resampling is independent of packet and period boundaries");
    require(whole.empty() && split.empty() && buffers(split) == std::vector<uint32_t>({2, 3}),
            "downsampling consumes skipped input and preserves completion order");
  }
  mono.enqueue({ramp.data(), 4, 4});
  mono.clear();
  require(mono.empty() && mono.completed.empty(), "stop discards pending input");
  quality();
  streaming();
  puts("Audio mixer tests passed.");
}
