/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The built-in microphones of a Mac
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from the AOP audio driver of Asahi Linux, sound/soc/apple/aop_audio.rs, under its MIT
 * license. Copyright The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#include "microphones.h"

#include "../rtkit/letters.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace desktop::apple_aop {
namespace {
using rtkit::letters;

// The arguments that are changed, each of which is its name, its size and its value. One is how the
// rings are laid out.
constexpr uint32_t kRingUnit = letters("alig");
constexpr struct {
  uint32_t name;
  uint64_t value;
} kArguments[] = {
    {letters("EC0p"), 0x020000},
    {letters("nCal"), 0},
    {kRingUnit, 64},
    {letters("AOPt"), 0},
};

// The parts of its sound: the microphones themselves, and the paths to the DMA controller, one for
// when the machine is awake and one that listens while it sleeps.
constexpr uint32_t kCapsules = letters("pdm0");
constexpr uint32_t kAwake = letters("hpai");
constexpr uint32_t kAsleep = letters("lpai");

// What is done with a part, and the properties it has.
constexpr uint32_t kAttach = 0xc3000002;
constexpr uint32_t kSet = 0xc3000005;
constexpr uint32_t kClocksProperty = 200;
constexpr uint32_t kPowerProperty = 202;
constexpr uint32_t kFilterProperty = 210;
constexpr uint32_t kChannelsProperty = 301;

constexpr uint32_t kStateOff = letters("idle");
constexpr uint32_t kStateReady = letters("pw1 ");
constexpr uint32_t kStateOn = letters("pwrd");

// The filter that makes samples at 48 kHz of each microphone's bits at 2.4 MHz: how much slower
// each of its three steps makes them, and the numbers the samples are multiplied by.
constexpr uint8_t kSlower[] = {15, 5, 2};
constexpr uint32_t kFilterLengths = 0x542c47;
constexpr uint32_t kFilterDelay = 15;
constexpr int32_t kFilter[120] = {
    904,       2178,     4689,     8970,     15822,    26263,    41539,     63132,     92755,
    132326,    183934,   249774,   332078,   433021,   554613,   698584,    866258,    1058434,
    1275270,   1516183,  1779769,  2063753,  2364974,  2679401,  3002198,   3327825,   3650176,
    3962759,   4258892,  4531929,  4775495,  4983712,  5151425,  5274399,   5349480,   5374726,
    9546,      44876,    133056,   301381,   558234,   866429,   1120863,   1147353,   738432,
    -268914,   -1887542, -3881134, -5718874, -6625661, -5743688, -2380181,  3725543,   12206628,
    22028339,  31644782, 39330626, 43601964, -1329,    -62893,   -318618,   -770400,   -1021722,
    -576072,   322646,   631607,   -76800,   -679048,  -82173,   775556,    265150,    -895918,
    -508051,   1015749,  827110,   -1113223, -1231915, 1167852,  1730941,   -1157674,  -2333048,
    1058391,   3050951,  -840062,  -3905181, 461005,   4928565,  139695,    -6179197,  -1059358,
    7773076,   2480115,  -9962241, -4805405, 13376338, 9144892,  -20116321, -20158372, 43566413,
    117165954,
};

#pragma pack(push, 1)
struct Attach {
  uint32_t reserved0 = 0;
  uint32_t all = 0xffffffff;
  uint32_t call = kAttach;
  uint32_t reserved1[5] = {};
  uint64_t length = 0x2c;
  uint32_t part = 0;
  uint32_t reserved2 = 0;
};
static_assert(sizeof(Attach) == 48);

struct Set {
  uint32_t reserved0 = 0;
  uint32_t all = 0xffffffff;
  uint32_t call = kSet;
  uint32_t reserved1[5] = {};
  uint32_t length = 0;
  uint32_t reserved2 = 0;
  uint32_t part = 0;
  uint32_t property = 0;
  uint32_t size = 0;
};
static_assert(sizeof(Set) == 52);

// What of the header its length counts.
constexpr uint32_t kCounted = 0x30;

struct Channels {
  uint32_t enabled = 7;
  uint32_t supported = 7;
  uint32_t listening = 1;
  uint32_t reserved = 7;
};

struct Filter {
  uint32_t delay = kFilterDelay;
  uint8_t slower[3] = {kSlower[0], kSlower[1], kSlower[2]};
  uint8_t reserved = 0;
  uint32_t lengths = kFilterLengths;
  uint32_t count = std::size(kFilter);
  int32_t numbers[std::size(kFilter)] = {};
};
static_assert(sizeof(Filter) == 496);

struct Clocks {
  uint32_t sampleBytes = 2;
  uint32_t source = letters("pll ");
  uint32_t microphones = 2'400'000;
  uint32_t controller = 24'000'000;
  uint32_t slow = 24'000'000;
  uint32_t fast = 24'000'000;
  uint32_t polarity = 256;
  uint8_t reserved0 = 0;
  uint32_t phase = 0;
  uint8_t reserved1 = 0;
  Filter filter;
  uint32_t hasTurnOn = 1;
  uint32_t turnOnMilliseconds = 20;
  uint8_t reserved2[16] = {};
  uint32_t hasSettle = 1;
  uint32_t settleMilliseconds = 50;
  uint8_t reserved3[70] = {};
};
static_assert(sizeof(Clocks) == 632);

struct State {
  uint32_t part = kAwake;
  uint32_t number = 0;
  uint32_t reserved0[3] = {};
  uint32_t state = 0;
  uint32_t on = 0;
  uint32_t reserved1[5] = {};
};
static_assert(sizeof(State) == 48);
#pragma pack(pop)

template <typename Value> std::span<const uint8_t> bytesOf(const Value &value) {
  return {reinterpret_cast<const uint8_t *>(&value), sizeof(value)};
}

Message attach(uint32_t part) {
  Attach message;
  message.part = part;
  auto bytes = bytesOf(message);
  return Message(bytes.begin(), bytes.end());
}

template <typename Value> Message set(uint32_t part, uint32_t property, const Value &value) {
  Set header;
  header.length = sizeof(value) + kCounted;
  header.part = part;
  header.property = property;
  header.size = sizeof(value);
  auto start = bytesOf(header);
  auto rest = bytesOf(value);
  Message message(start.begin(), start.end());
  message.insert(message.end(), rest.begin(), rest.end());
  return message;
}

Filter filter() {
  Filter filter;
  std::copy(std::begin(kFilter), std::end(kFilter), filter.numbers);
  return filter;
}

// How much louder they are made, which is 36 dB: someone speaking near the laptop arrives at about
// -62 dB, and -26 dB is usual for speech.
constexpr float kGain = 63.1f;

// What is below 60 Hz is taken out: the constant part of their samples, and rumble.
constexpr float kKept = 0.992207f; // 1 / (1 + 2 pi 60 / 48000)
} // namespace

bool prepare(std::span<uint8_t> arguments) {
  constexpr size_t kHeader = 2 * sizeof(uint32_t);
  auto word = [&](size_t at) {
    uint32_t value;
    std::memcpy(&value, arguments.data() + at, sizeof(value));
    return value;
  };
  auto size = [&](size_t at) -> size_t { return word(at + sizeof(uint32_t)); };
  auto laidOut = false;
  for (size_t at = 0; at < arguments.size(); at += kHeader + size(at)) {
    if ((arguments.size() - at < kHeader) || (size(at) > arguments.size() - at - kHeader)) {
      return false;
    }
    laidOut |= (word(at) == kRingUnit) && size(at);
  }
  if (!laidOut) {
    return false;
  }
  for (size_t at = 0; at < arguments.size(); at += kHeader + size(at)) {
    for (const auto &[name, value] : kArguments) {
      if (word(at) == name) {
        auto into = arguments.subspan(at + kHeader, size(at));
        std::fill(into.begin(), into.end(), 0);
        std::memcpy(into.data(), &value, std::min(into.size(), sizeof(value)));
      }
    }
  }
  return true;
}

std::vector<Message> setUp() {
  Clocks clocks;
  clocks.filter = filter();
  return {attach(kCapsules),
          attach(kAwake),
          attach(kAsleep),
          set(kAsleep, kChannelsProperty, Channels()),
          set(kCapsules, kClocksProperty, clocks),
          set(kCapsules, kFilterProperty, filter())};
}

Message turn(Power power, uint32_t number) {
  State state;
  state.number = number;
  state.state = (power == Power::kOff) ? kStateOff : (power == Power::kOn) ? kStateOn : kStateReady;
  state.on = (power == Power::kOn) || (power == Power::kReadyAgain);
  return set(kAwake, kPowerProperty, state);
}

int16_t Mixer::mix(const float (&frame)[kMicrophones]) {
  auto sample = (frame[0] + frame[1] + frame[2]) / kMicrophones;
  if (!std::isfinite(sample)) {
    return 0;
  }
  after_ = kKept * (after_ + sample - before_);
  before_ = sample;
  return static_cast<int16_t>(std::lround(std::clamp(after_ * kGain * 32768, -32768.0f, 32767.0f)));
}
} // namespace desktop::apple_aop
