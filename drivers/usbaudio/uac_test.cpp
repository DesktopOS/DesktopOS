/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB audio tests
 *   Desktop Drivers
 **********************************************************/
#include "uac.h"

#include <array>
#include <cstdio>
#include <vector>

using namespace desktop::usb_audio;

namespace {
int failures = 0;

void expect(bool okay, const char *what) {
  if (!okay) {
    printf("FAILED: %s\n", what);
    ++failures;
  }
}

using Bytes = std::vector<uint8_t>;

// QEMU's usb-audio (hw/usb/dev-audio.c): a version 1 speaker behind one feature unit, 48 kHz
// stereo S16 on an endpoint of 192 bytes a millisecond.
const Bytes kQemuControl{
    0x09, 0x24, 0x01, 0x00, 0x01, 0x2b, 0x00, 0x01, 0x01,                         // header
    0x0c, 0x24, 0x02, 0x01, 0x01, 0x01, 0x00, 0x02, 0x03, 0x00, 0x00, 0x06,       // USB in
    0x0d, 0x24, 0x06, 0x02, 0x01, 0x02, 0x01, 0x00, 0x02, 0x00, 0x02, 0x00, 0x07, // feature unit
    0x09, 0x24, 0x03, 0x03, 0x01, 0x03, 0x00, 0x02, 0x08,                         // speaker
};
const Bytes kQemuFormat{
    0x07, 0x24, 0x01, 0x01, 0x00, 0x01, 0x00,                         // general
    0x0b, 0x24, 0x02, 0x01, 0x02, 0x02, 0x10, 0x01, 0x80, 0xbb, 0x00, // format type
    0x07, 0x25, 0x01, 0x00, 0x00, 0x00, 0x00,                         // endpoint
};

void versionOne() {
  Topology topology;
  expect(parseTopology(kQemuControl, topology), "QEMU's control interface");
  expect(topology.version == Version::kOne, "its version");
  expect(topology.streaming == std::vector<uint8_t>{1}, "its streaming interface");
  auto path = topology.playing(1);
  expect(path && (path->terminal == 0x0301) && (path->features == std::vector<uint8_t>{2}) &&
             path->selections.empty(),
         "the way to its speaker");
  expect(!topology.recording(3) && !topology.playing(9), "no way that is not there");
  const auto *feature = topology.find(2);
  expect(feature && (feature->controls.size() == 3) && feature->controls[0].mute &&
             !feature->controls[0].volume && feature->controls[2].volume,
         "its feature unit's controls");

  auto format =
      parseFormat(Version::kOne,
                  {.number = 1, .descriptors = kQemuFormat, .endpoints = {{0x01, 0x0d, 1, 192}}});
  expect(format && format->plays && (format->terminal == 1) && (format->channels == 2) &&
             (format->sampleBytes == 2) && (format->rates == std::vector<uint32_t>{48000}) &&
             !format->setsRate && !format->feedback.address,
         "its format");
  expect(format && format->takes(48000) && !format->takes(44100), "its rate");
  expect(!parseFormat(Version::kOne, {.number = 0, .descriptors = {}, .endpoints = {}}),
         "setting 0 streams nothing");

  // A format cut short, one of floating point, and a range of rates.
  expect(!parseFormat(Version::kOne, {.number = 1,
                                      .descriptors = std::span(kQemuFormat).first(12),
                                      .endpoints = {{0x01, 0x0d, 1, 192}}}),
         "a descriptor cut short");
  auto floating = kQemuFormat;
  floating[5] = 3;
  expect(!parseFormat(Version::kOne,
                      {.number = 1, .descriptors = floating, .endpoints = {{0x01, 0x0d, 1, 192}}}),
         "floating point");
  const Bytes range{0x07, 0x24, 0x01, 0x01, 0x00, 0x01, 0x00, 0x0e, 0x24, 0x02,
                    0x01, 0x02, 0x03, 0x18, 0x00, 0x40, 0x1f, 0x00, 0x00, 0x77,
                    0x01, 0x07, 0x25, 0x01, 0x01, 0x00, 0x00, 0x00};
  auto ranged = parseFormat(
      Version::kOne,
      {.number = 2, .descriptors = range, .endpoints = {{0x02, 0x05, 1, 600}, {0x81, 0x01, 1, 3}}});
  expect(ranged && (ranged->sampleBytes == 3) && ranged->takes(8000) && ranged->takes(96000) &&
             !ranged->takes(192000) && ranged->setsRate,
         "a range of rates");
  expect(ranged && (ranged->feedback.address == 0x81), "feedback without its usage bits");
}

// A version 2 headset, as tools/usb/headset.py describes itself: a clock the rate is set on, a
// stereo stream to headphones with a feature unit, and a microphone behind a selector, with the
// sidetone from one to the other through a mixer.
const Bytes kHeadsetControl{
    0x09, 0x24, 0x01, 0x00, 0x02, 0x04, 0x00, 0x00, 0x00,             // header, length left out
    0x08, 0x24, 0x0a, 0x10, 0x03, 0x07, 0x00, 0x00,                   // clock source
    0x11, 0x24, 0x02, 0x01, 0x01, 0x01, 0x00, 0x10, 0x02, 0x03, 0x00, // USB in
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,                               //
    0x11, 0x24, 0x02, 0x05, 0x02, 0x04, 0x03, 0x10, 0x01, 0x00, 0x00, // microphone
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,                               //
    0x0c, 0x24, 0x04, 0x07, 0x02, 0x05, 0x01, 0x02, 0x03, 0x00, 0x00, // mixer: 5 and 1
    0x00,                                                             //
    0x12, 0x24, 0x06, 0x02, 0x07, 0x03, 0x00, 0x00, 0x00, 0x0c, 0x00, // feature unit
    0x00, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x00,                         //
    0x0c, 0x24, 0x03, 0x03, 0x02, 0x04, 0x05, 0x02, 0x10, 0x00, 0x00, // headphones
    0x00,                                                             //
    0x08, 0x24, 0x05, 0x08, 0x01, 0x05, 0x00, 0x00,                   // selector
    0x0c, 0x24, 0x03, 0x06, 0x01, 0x01, 0x00, 0x08, 0x10, 0x00, 0x00, // USB out
    0x00,                                                             //
};
const Bytes kHeadsetFormat{
    0x10, 0x24, 0x01, 0x01, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x02, // general
    0x03, 0x00, 0x00, 0x00, 0x00,                                     //
    0x06, 0x24, 0x02, 0x01, 0x04, 0x18,                               // format type
    0x08, 0x25, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,                   // endpoint
};

void versionTwo() {
  Topology topology;
  expect(parseTopology(kHeadsetControl, topology) && (topology.version == Version::kTwo),
         "a version 2 control interface");
  auto playing = topology.playing(1);
  expect(playing && (playing->terminal == 0x0402) && worn(playing->terminal) &&
             (playing->features == std::vector<uint8_t>{2}),
         "the way to the headphones, past the sidetone");
  auto recording = topology.recording(6);
  expect(recording && (recording->terminal == 0x0402) && recording->features.empty() &&
             (recording->selections == std::vector<Selection>{{8, 1}}),
         "the way from the microphone");
  const auto *clock = topology.find(0x10);
  expect(clock && (clock->kind == Unit::Kind::kClock) && clock->setsRate, "the clock");
  const auto *feature = topology.find(2);
  expect(feature && (feature->controls.size() == 3) && feature->controls[0].mute &&
             !feature->controls[0].volume && feature->controls[1].volume,
         "a version 2 feature unit's controls");

  auto format =
      parseFormat(Version::kTwo, {.number = 1,
                                  .descriptors = kHeadsetFormat,
                                  .endpoints = {{0x01, 0x05, 1, 104}, {0x81, 0x11, 4, 4}}});
  expect(format && (format->channels == 2) && (format->sampleBytes == 4) && format->takes(96000) &&
             (format->feedback.address == 0x81),
         "a version 2 format");

  // Units that feed each other end the search.
  Bytes loop{0x09, 0x24, 0x01, 0x00, 0x01, 0x00, 0x00, 0x01, 0x01, 0x08, 0x24, 0x04,
             0x01, 0x02, 0x02, 0x02, 0x00, 0x08, 0x24, 0x04, 0x02, 0x02, 0x01, 0x01,
             0x00, 0x09, 0x24, 0x03, 0x03, 0x01, 0x03, 0x00, 0x01, 0x00};
  Topology looped;
  expect(parseTopology(loop, looped) && !looped.playing(9), "a loop of units");
}

void choices() {
  auto made = [](uint8_t setting, uint8_t channels, uint8_t bytes, uint32_t most) {
    Format format{.setting = setting, .channels = channels, .sampleBytes = bytes, .plays = true};
    format.data = {.address = 1, .attributes = 5, .interval = 1, .bytes = most};
    format.lowest = 8000;
    format.highest = 192000;
    return format;
  };
  const std::vector<Format> formats{made(1, 8, 2, 1024), made(2, 1, 2, 1024), made(3, 2, 3, 1024),
                                    made(4, 2, 2, 1024), made(5, 2, 2, 100)};
  auto chosen = choose(formats, 48000, true);
  expect((chosen.size() == 4) && (chosen[0].setting == 4) && (chosen[1].setting == 3) &&
             (chosen[2].setting == 1) && (chosen[3].setting == 2),
         "the best format first, without one that has no room");
  expect(choose(formats, 384000, true).empty(), "no format for a rate none takes");

  const Bytes range{2, 0,    0x44, 0xac, 0, 0, 0x44, 0xac, 0, 0,    0,    0, 0,
                    0, 0x80, 0xbb, 0,    0, 0, 0x77, 0x01, 0, 0x80, 0xbb, 0, 0};
  expect(rangeHolds(range, 44100) && rangeHolds(range, 48000) && rangeHolds(range, 96000) &&
             !rangeHolds(range, 88200) && !rangeHolds(range, 32000) && !rangeHolds({}, 48000),
         "a clock's rates");
  expect(!rangeHolds(std::span(range).first(14), 48000), "a range cut short");

  expect(unity({-127 * 256, 0, 256}) == 0, "0 dB at the top");
  expect(unity({-60 * 256, 6 * 256, 384}) == 0, "0 dB within the range");
  expect(unity({-100, 50, 30}) == -10, "the step below 0 dB");
  expect(unity({-50 * 256, -10 * 256, 256}) == -10 * 256, "a range below 0 dB");
  expect(unity({256, 512, 1}) == 256, "a range above it");
}

void samples() {
  const std::array<int16_t, 4> frames{0x1234, -2, 100, 200};
  Format format{.channels = 2, .sampleBytes = 3};
  std::array<uint8_t, 32> bytes{};
  encode(format, frames, bytes.data());
  expect((bytes[0] == 0) && (bytes[1] == 0x34) && (bytes[2] == 0x12) && (bytes[4] == 0xfe) &&
             (bytes[5] == 0xff),
         "S16 in the high bytes of 24 bits");
  std::array<int16_t, 4> back{};
  decode(format, bytes.data(), back);
  expect(back == frames, "24 bits and back");

  format = {.channels = 1, .sampleBytes = 2};
  encode(format, frames, bytes.data());
  decode(format, bytes.data(), back);
  expect((back[0] == (0x1234 - 2) / 2) && (back[1] == back[0]) && (back[2] == 150),
         "both channels in one, and one on both");

  format = {.channels = 4, .sampleBytes = 2};
  bytes.fill(0xff);
  encode(format, frames, bytes.data());
  expect(!bytes[4] && !bytes[7] && (bytes[8] == 100), "silence on the other channels");
}

void pacing() {
  Pacer full(44100, true, 1, 48);
  uint32_t frames = 0;
  for (unsigned packet = 0; packet < 1000; ++packet) {
    auto each = full.next();
    expect((each == 44) || (each == 45), "44.1 kHz in whole frames a millisecond");
    frames += each;
  }
  expect((frames == 44100) || (frames == 44099), "44.1 kHz over a second");
  expect(Pacer(48000, true, 1, 48).most(4) == 192, "the most a block takes");

  // Full speed: 10.14 in three bytes, 48.05 frames a millisecond.
  Pacer device(48000, true, 1, 100);
  auto value = static_cast<uint32_t>(48.05 * (1 << 14));
  std::array<uint8_t, 4> feedback{static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8),
                                  static_cast<uint8_t>(value >> 16)};
  expect(device.follow(std::span(feedback).first(3)) && (device.millihertz() / 1000 == 48049),
         "full-speed feedback");
  frames = 0;
  for (unsigned packet = 0; packet < 1000; ++packet) {
    frames += device.next();
  }
  expect((frames >= 48049) && (frames <= 48050), "frames at the device's rate");

  // High speed: 16.16 a microframe, and packets every millisecond.
  Pacer high(48000, false, 4, 100);
  value = static_cast<uint32_t>(5.99 * (1 << 16));
  auto put = [&](uint32_t raw) {
    for (unsigned at = 0; at < 4; ++at) {
      feedback[at] = static_cast<uint8_t>(raw >> (8 * at));
    }
  };
  put(value);
  expect(high.follow(feedback) && (high.millihertz() / 1000 == 47919), "high-speed feedback");
  // The same for the whole interval, as some devices send, and no rate at all.
  put(value * 8);
  expect(high.follow(feedback) && (high.millihertz() / 1000 == 47919), "feedback an interval");
  put(5u << 16);
  expect(!high.follow(feedback) && (high.millihertz() / 1000 == 47919), "feedback too far off");
  put(0);
  expect(!high.follow(feedback) && !high.follow({}), "no feedback");
}
} // namespace

int main() {
  versionOne();
  versionTwo();
  choices();
  samples();
  pacing();
  if (!failures) {
    printf("USB audio: all passed\n");
  }
  return failures ? 1 : 0;
}
