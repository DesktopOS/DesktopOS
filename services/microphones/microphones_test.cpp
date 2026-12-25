/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What programs hear of a microphone, and what the bar says
 *   Desktop Microphone Service
 **********************************************************/
#include "feed.h"
#include "item.h"

#include <cmath>
#include <cstdio>
#include <numbers>

namespace {
using namespace desktop;
using namespace desktop::microphones;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

constexpr double kTone = 1000;

// A device's sound: a tone on the left and half of it on the right.
std::vector<uint8_t> tone(uint32_t rate, uint32_t from, uint32_t frames, double height) {
  std::vector<uint8_t> bytes;
  for (uint32_t frame = from; frame < from + frames; ++frame) {
    auto value = height * std::sin(2 * std::numbers::pi * kTone * frame / rate);
    for (auto each : {value, value / 2}) {
      auto sample = static_cast<uint16_t>(static_cast<int16_t>(std::lround(each)));
      bytes.push_back(static_cast<uint8_t>(sample));
      bytes.push_back(static_cast<uint8_t>(sample >> 8));
    }
  }
  return bytes;
}

// How high the tone is in every `step`th sample, and how far the rest is from it.
struct Fit {
  double height = 0, rest = 0;
};
Fit fit(const std::vector<int16_t> &samples, size_t offset, size_t step, uint32_t rate) {
  // Past what the filter takes to settle.
  size_t from = rate / 50, count = samples.size() / step;
  double sine = 0, cosine = 0;
  for (size_t at = from; at < count; ++at) {
    auto angle = 2 * std::numbers::pi * kTone * static_cast<double>(at) / rate;
    sine += samples[at * step + offset] * std::sin(angle);
    cosine += samples[at * step + offset] * std::cos(angle);
  }
  auto scale = 2.0 / static_cast<double>(count - from);
  sine *= scale;
  cosine *= scale;
  Fit result{std::hypot(sine, cosine), 0};
  for (size_t at = from; at < count; ++at) {
    auto angle = 2 * std::numbers::pi * kTone * static_cast<double>(at) / rate;
    result.rest =
        std::max(result.rest, std::abs(samples[at * step + offset] - sine * std::sin(angle) -
                                       cosine * std::cos(angle)));
  }
  return result;
}

// One second of a device's tone, in the periods a program asked for: whole, on time, and as loud
// as the device had it.
void hear(uint32_t deviceRate, uint32_t rate, uint32_t channels, uint32_t frames) {
  constexpr double kHeight = 12000;
  constexpr uint64_t kBegan = 5'000'000;
  Feed feed(rate, channels, frames, deviceRate);
  std::vector<int16_t> heard;
  auto deviceFrames = deviceRate / 100;
  bool whole = true, onTime = true;
  for (uint32_t period = 0; period < 100; ++period) {
    auto end = kBegan + uint64_t{period + 1} * 10'000;
    feed.add(tone(deviceRate, period * deviceFrames, deviceFrames, kHeight), end, 65536,
             [&](std::span<const int16_t> samples, uint64_t time) {
               whole &= samples.size() == size_t{frames} * channels;
               // Less what the filter holds back, a few milliseconds at the lowest rates.
               auto should = kBegan + heard.size() / channels * 1'000'000 / rate;
               onTime &= (time + 10'000 > should) && (time < should + 10'000);
               heard.insert(heard.end(), samples.begin(), samples.end());
             });
  }
  char what[128];
  auto say = [&](const char *problem) {
    snprintf(what, sizeof(what), "%u Hz to %u Hz, %u channel(s), %u frames: %s", deviceRate, rate,
             channels, frames, problem);
    return what;
  };
  check(whole, say("a period has the wrong length"));
  check(onTime, say("a period has the wrong time"));
  auto count = heard.size() / channels;
  check(count + frames + rate / 100 > rate && count <= rate, say("sound is missing"));
  if (count < rate / 2) {
    return;
  }
  auto left = fit(heard, 0, channels, rate);
  auto expected = channels == 1 ? kHeight * .75 : kHeight;
  check(std::abs(left.height - expected) < expected / 100, say("the tone has another height"));
  check(left.rest < expected / 100, say("the tone is broken"));
  if (channels == 2) {
    auto right = fit(heard, 1, channels, rate);
    check(std::abs(right.height - kHeight / 2) < kHeight / 100, say("the right channel is wrong"));
  }
}

void testFeed() {
  hear(48000, 48000, 2, 480);
  hear(48000, 48000, 1, 1024);
  hear(48000, 44100, 1, 441);
  hear(48000, 16000, 1, 160);
  hear(48000, 8000, 2, 800);
  hear(44100, 48000, 2, 480);
  hear(48000, 192000, 1, 1920);

  check(gainOfLevel(0) == 0 && gainOfLevel(50) == 65536 && gainOfLevel(100) == 8 * 65536,
        "a level has the wrong gain");
  // Louder than there is room for stops at the loudest there is, and a muted one is silent.
  for (uint32_t gain : {8u * 65536, 0u}) {
    Feed feed(48000, 2, 480, 48000);
    int highest = 0, lowest = 0;
    feed.add(tone(48000, 0, 480, 30000), 0, gain, [&](std::span<const int16_t> samples, uint64_t) {
      highest = *std::ranges::max_element(samples);
      lowest = *std::ranges::min_element(samples);
    });
    check(highest == (gain ? 32767 : 0) && lowest == (gain ? -32768 : 0),
          "a gain was not limited to the samples there are");
  }
}

void testItem() {
  check(!stateOf({}).shown, "a microphone nobody uses is on the bar");
  Shown shown;
  shown.programs = {"/User/Apps/Chromium/Chromium", "/User/Apps/Chromium/Chromium", "mic"};
  auto state = stateOf(shown);
  check(state.shown && (state.tooltip == "Microphone in use by Chromium, mic") &&
            (state.icon.picture == bar::Picture::Microphone),
        "the tooltip does not name each program once");
  check((state.popup == bar::Popup::Level) && (state.level.toggles.size() == 1) &&
            state.level.choices.empty(),
        "one microphone is offered as a choice");
  shown.muted = true;
  shown.microphones = {{"a", "Headset microphone"}, {"b", "Microphone"}};
  shown.chosen = "b";
  state = stateOf(shown);
  check((state.tooltip == "Muted microphone in use by Chromium, mic") &&
            (state.icon.picture == bar::Picture::MicrophoneMuted) && state.level.toggles[0].on &&
            (state.level.choices.size() == 2) && (state.level.chosen == "b"),
        "a muted microphone is not shown as one");
  shown.programs.clear();
  check(stateOf(shown).shown, "muted microphones are not on the bar");
  shown.muted = false;
  check(!stateOf(shown).shown, "microphones no longer muted are on the bar");
  shown.toggled = true;
  check(stateOf(shown).shown, "microphones a key just unmuted are not on the bar");
  shown.toggled = false;
  shown.last = {"mic"};
  check(stateOf(shown).shown && (stateOf(shown).tooltip == "Microphone was used by mic"),
        "a microphone just used is not named");
}
} // namespace

int main() {
  testFeed();
  testItem();
  return failures ? 1 : 0;
}
