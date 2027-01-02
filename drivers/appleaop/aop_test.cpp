/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Driver of the built-in microphones of a Mac
 *   Desktop Drivers
 **********************************************************/
// How a Mac's always-on processor and its driver use each other's services, and what it is told of
// the microphones, on the build machine.
#include "../rtkit/letters.h"
#include "endpoint.h"
#include "microphones.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace desktop::apple_aop {
namespace {
int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

using Bytes = std::vector<uint8_t>;

template <typename Value> void append(Bytes &bytes, Value value) {
  auto *at = reinterpret_cast<const uint8_t *>(&value);
  bytes.insert(bytes.end(), at, at + sizeof(value));
}

template <typename Value> Value valueAt(const Bytes &bytes, size_t at) {
  Value value{};
  if (at + sizeof(value) <= bytes.size()) {
    std::memcpy(&value, bytes.data() + at, sizeof(value));
  }
  return value;
}

constexpr uint64_t kMessage = uint64_t{1} << 48;
constexpr size_t kRingHeader = 0xc0;

// The processor's side of an endpoint, whose rings are a half of its memory each.
struct Processor {
  static constexpr uint64_t kAddress = 0x10000000;
  static constexpr size_t kUnits = 0x80;
  static constexpr size_t kRing = kUnits / 2 * 64;
  static constexpr size_t kEntries = kRing - kRingHeader;

  Bytes memory;
  std::vector<uint64_t> sent;
  std::map<uint32_t, std::string> announced;
  Endpoint endpoint{{
      .allocate = [this](size_t size) -> std::optional<rtkit::Shared> {
        memory.resize(size);
        return rtkit::Shared{memory.data(), kAddress};
      },
      .send = [this](uint64_t message) { sent.push_back(message); },
      .fence = [] {},
      .announced = [this](uint32_t channel, const std::string &name) { announced[channel] = name; },
  }};

  uint32_t &word(size_t ring, size_t at) {
    return *reinterpret_cast<uint32_t *>(memory.data() + ring + at);
  }

  bool start() {
    endpoint.start();
    if (!endpoint.take(0x80 * kMessage) || !endpoint.take(0xa0 * kMessage) ||
        !endpoint.take(0x89 * kMessage | (kUnits << 16)) || (memory.size() != kUnits * 64)) {
      return false;
    }
    word(0, 0) = word(kRing, 0) = kEntries;
    auto size = uint64_t{kRing / 64} << 16;
    return endpoint.take(0x8a * kMessage | size) && endpoint.take(0x8c * kMessage) &&
           endpoint.take(0x8b * kMessage | (uint64_t{kRing / 64} << 32) | size) &&
           endpoint.take(0x86 * kMessage);
  }

  // Writes an entry as the processor does and says so.
  bool put(uint32_t channel, uint8_t category, uint16_t subject, uint16_t tag,
           const Bytes &payload) {
    Bytes bytes;
    append(bytes, uint32_t{0x20504f41});
    append(bytes, static_cast<uint32_t>(40 + payload.size()));
    append(bytes, channel);
    append(bytes, uint32_t{0});
    bytes.resize(bytes.size() + 16);
    append(bytes, static_cast<uint32_t>(payload.size()));
    append(bytes, uint8_t{2});
    append(bytes, category);
    append(bytes, subject);
    append(bytes, tag);
    bytes.resize(16 + 40);
    bytes.insert(bytes.end(), payload.begin(), payload.end());

    auto at = word(kRing, 0x80);
    if (at + bytes.size() > kEntries) {
      std::memcpy(memory.data() + kRing + kRingHeader + at, bytes.data(), 16);
      at = 0;
    }
    std::memcpy(memory.data() + kRing + kRingHeader + at, bytes.data(), bytes.size());
    word(kRing, 0x80) = static_cast<uint32_t>((at + bytes.size() + 63) / 64 * 64 % kEntries);
    return endpoint.take(0x85 * kMessage);
  }

  // Takes the one entry the driver wrote, with its header, or nothing.
  Bytes take() {
    auto at = word(0, 0x40);
    if (at == word(0, 0x80)) {
      return {};
    }
    auto size = [&] { return word(kRingHeader + at, 4); };
    if (at + 16 + size() > kEntries) {
      at = 0;
    }
    auto from = memory.begin() + static_cast<ptrdiff_t>(kRingHeader + at);
    Bytes bytes(from, from + 16 + size());
    word(0, 0x40) = static_cast<uint32_t>((at + bytes.size() + 63) / 64 * 64 % kEntries);
    return bytes;
  }
};

Bytes service(const char *name, uint32_t channel) {
  Bytes bytes(44);
  std::strncpy(reinterpret_cast<char *>(bytes.data()), name, 20);
  std::memcpy(bytes.data() + 32, &channel, sizeof(channel));
  return bytes;
}

void endpoints() {
  Processor processor;
  check("no call before it is ready", !processor.endpoint.call(1, {}, nullptr));
  check("a start", processor.start());
  check("what is said to start",
        processor.sent == std::vector<uint64_t>{0x80 * kMessage, 0xa0 * kMessage,
                                                0xa1 * kMessage | Processor::kAddress,
                                                0xa3 * kMessage});
  check("its services",
        processor.put(0, 0, 0xc0, 0, service(kAudioService, 7)) &&
            processor.put(0, 0, 0xc0, 0, service("a-name-of-20-letters", 8)) &&
            (processor.announced ==
             std::map<uint32_t, std::string>{{7, "aop-audio"}, {8, "a-name-of-20-letters"}}));
  check("a service with no name", !processor.put(0, 0, 0xc0, 0, Bytes(20)));
  check("another report", processor.put(0, 0, 0xc4, 0, Bytes(64)));

  std::vector<uint32_t> results;
  auto done = [&](uint32_t result) { results.push_back(result); };
  const Bytes input{1, 2, 3, 4};
  check("a call", processor.endpoint.call(7, input, done));
  auto entry = processor.take();
  auto tag = valueAt<uint16_t>(entry, 16 + 24);
  check("as it is written", (entry.size() == 16 + 40 + 4) && (valueAt<uint32_t>(entry, 8) == 7) &&
                                !valueAt<uint32_t>(entry, 12) && (entry[16] == 2) &&
                                (valueAt<uint32_t>(entry, 16 + 16) == 4) && (entry[16 + 20] == 2) &&
                                (entry[16 + 21] == 0x10) &&
                                (valueAt<uint16_t>(entry, 16 + 22) == 0x20) && tag &&
                                (Bytes(entry.begin() + 56, entry.end()) == input));
  check("an answer to another", processor.put(7, 0x20, 0x84, tag + 1, Bytes(4)) && results.empty());
  check("its answer",
        processor.put(7, 0x20, 0x84, tag, {5, 0, 0, 0}) && (results == std::vector<uint32_t>{5}));
  check("its answer again",
        processor.put(7, 0x20, 0x84, tag, {6, 0, 0, 0}) && (results.size() == 1));

  // Often enough to go around both rings several times.
  auto passed = true;
  results.clear();
  for (const auto &message : setUp()) {
    for (auto times = 0; times < 20; ++times) {
      passed = passed && processor.endpoint.call(7, message, done);
      entry = processor.take();
      passed = passed && (entry.size() == 56 + message.size()) &&
               std::equal(message.begin(), message.end(), entry.begin() + 56) &&
               processor.put(7, 0x20, 0xa0, valueAt<uint16_t>(entry, 16 + 24),
                             Bytes(static_cast<size_t>(4 + times * 8)));
    }
  }
  check("many calls", passed && (results == std::vector<uint32_t>(6 * 20)));
  check("an answer with no result",
        processor.endpoint.call(7, input, done) &&
            !processor.put(7, 0x20, 0x84, valueAt<uint16_t>(processor.take(), 16 + 24), {}));
  check("more than fits", !processor.endpoint.call(7, Bytes(Processor::kRing), done));
}

void arguments() {
  using rtkit::letters;
  Bytes list;
  auto add = [&](uint32_t name, const Bytes &value) {
    append(list, name);
    append(list, static_cast<uint32_t>(value.size()));
    list.insert(list.end(), value.begin(), value.end());
  };
  add(letters("EC0p"), Bytes(8, 0xff));
  add(letters("keep"), {1, 2, 3, 4, 5, 6});
  auto before = list;
  check("no layout of the rings", !prepare(list) && (list == before));
  add(letters("alig"), Bytes(4, 0xff));
  add(letters("AOPt"), {1, 0, 0, 0});
  add(letters("nCal"), {1, 0, 0, 0});
  before = list;
  check("its arguments", prepare(list) && (list.size() == before.size()));
  check("those that are changed", (valueAt<uint64_t>(list, 8) == 0x20000) &&
                                      (valueAt<uint32_t>(list, 38) == 64) &&
                                      !valueAt<uint32_t>(list, 50) && !valueAt<uint32_t>(list, 62));
  check("and the rest", std::equal(list.begin() + 16, list.begin() + 38, before.begin() + 16));
  auto cut = list;
  cut.pop_back();
  check("a list that is cut off", !prepare(cut));
  cut.resize(list.size() + 3);
  check("or has more at its end", !prepare(cut));
}

void telling() {
  auto messages = setUp();
  std::vector<size_t> sizes;
  for (const auto &message : messages) {
    sizes.push_back(message.size());
    check("who it is for",
          !valueAt<uint32_t>(message, 0) && (valueAt<uint32_t>(message, 4) == 0xffffffff));
  }
  check("what it is told", sizes == std::vector<size_t>{48, 48, 48, 52 + 16, 52 + 632, 52 + 496});
  if (messages.size() != 6) {
    return;
  }
  check("a part", (valueAt<uint32_t>(messages[0], 8) == 0xc3000002) &&
                      (valueAt<uint64_t>(messages[0], 32) == 0x2c) &&
                      (valueAt<uint32_t>(messages[0], 40) == 0x70646d30));
  const auto &clocks = messages[4];
  check("a property", (valueAt<uint32_t>(clocks, 8) == 0xc3000005) &&
                          (valueAt<uint32_t>(clocks, 32) == 632 + 0x30) &&
                          (valueAt<uint32_t>(clocks, 40) == 0x70646d30) &&
                          (valueAt<uint32_t>(clocks, 44) == 200) &&
                          (valueAt<uint32_t>(clocks, 48) == 632));
  check("the filter in it", std::equal(clocks.begin() + 52 + 34, clocks.begin() + 52 + 34 + 496,
                                       messages[5].begin() + 52));
  check("and after it", (valueAt<uint32_t>(clocks, 52 + 34 + 496 + 4) == 20) &&
                            (valueAt<uint32_t>(clocks, 52 + 34 + 496 + 28) == 50));

  auto on = turn(Power::kOn, 3);
  check("turning them on",
        (on.size() == 52 + 48) && (valueAt<uint32_t>(on, 44) == 202) &&
            (valueAt<uint32_t>(on, 52) == 0x68706169) && (valueAt<uint32_t>(on, 56) == 3) &&
            (valueAt<uint32_t>(on, 72) == 0x70777264) && (valueAt<uint32_t>(on, 76) == 1));
  check("and off", (valueAt<uint32_t>(turn(Power::kOff, 4), 72) == 0x69646c65) &&
                       !valueAt<uint32_t>(turn(Power::kOff, 4), 76));
}

// How much louder a tone comes out of the mixer than it went in, with a constant added to it.
double heard(double hertz, float constant) {
  Mixer mixer;
  double sum = 0;
  constexpr unsigned kSamples = kRate;
  for (unsigned index = 0; index < 2 * kSamples; ++index) {
    auto tone = 0.01 * std::sin(2 * std::numbers::pi * hertz * index / kRate);
    auto sample = static_cast<float>(tone) + constant;
    auto mixed = mixer.mix({sample, sample, sample}) / 32768.0;
    sum += (index >= kSamples) ? mixed * mixed : 0;
  }
  return std::sqrt(sum / kSamples * 2) / 0.01;
}

void mixing() {
  auto usual = heard(1000, 0);
  check("a voice", (usual > 25) && (usual < 40));
  check("with a constant", std::abs(heard(1000, 0.2f) / usual - 1) < 0.01);
  check("a rumble", heard(10, 0) / usual < 0.2);
  check("nothing", heard(0, 0.5f) < 0.1);
  Mixer mixer;
  check("too loud", (mixer.mix({9, 9, 9}) == 32767) && (mixer.mix({-9, -9, -9}) == -32768));
  auto none = std::numeric_limits<float>::quiet_NaN();
  check("no number", !mixer.mix({none, 0, 0}) && (std::abs(mixer.mix({-9, -9, -9})) > 30000));
}
} // namespace
} // namespace desktop::apple_aop

int main() {
  desktop::apple_aop::endpoints();
  desktop::apple_aop::arguments();
  desktop::apple_aop::telling();
  desktop::apple_aop::mixing();
  if (desktop::apple_aop::failures) {
    return 1;
  }
  std::printf("Every check passed.\n");
}
