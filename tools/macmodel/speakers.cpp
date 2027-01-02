/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The speakers
 *   The Mac Model
 **********************************************************/
#include "speakers.h"

#include "i2c.h"
#include "input.h"
#include "monitor.h"
#include "phy.h"
#include "power.h"
#include "sound.h"

namespace desktop::macmodel {
namespace {
// Each in the order of its slot: left and right, of woofers, tweeters and woofers.
constexpr uint32_t kSpeakers = 6;
bool isTweeter(uint32_t speaker) { return speaker / 2 == 1; }

// What lets them run. Each starts within so many nanoseconds, and again after a reset.
constexpr uint32_t kRunPin = 178;
constexpr uint64_t kStartTime = 1000000;

constexpr uint32_t kReset = 0x01;
constexpr uint32_t kPower = 0x02;
constexpr uint32_t kModePlaying = 0;
constexpr uint32_t kModeOff = 2;

// By page, 256 apart.
struct Chip {
  Kept registers;
  uint32_t page;

  // When it was let run or reset, and how many frames it has played since it was turned on.
  uint64_t since;
  uint64_t reset;
  uint64_t played;
};
Chip Chips[kSpeakers];
bool Wanted;

bool Broken;
uint32_t LoudSinceBroken[kSpeakers] = {};

// What was played and is not measured yet.
constexpr uint32_t kLine = 2048;
int16_t Line[kLine][kSpeakers];
uint32_t LineFirst;
uint32_t LineCount;

uint32_t modeOf(const Chip &chip) { return chip.registers.at(kPower) & 3; }

// The chip, once it runs. Without its pin it forgets everything.
Chip &chipOf(uint32_t speaker) {
  auto &chip = Chips[speaker];
  auto since = drivesHighSince(kRunPin);
  if (!since) {
    fail("a speaker's amplifier used while its pin holds it off, of speaker", speaker);
  }
  if (since != chip.since) {
    clear(&chip, sizeof(chip));
    chip.since = chip.reset = since;
    chip.registers.set(kPower, 0x1a);
    chip.registers.set(0x03, 0x28);
  }
  if (nanoseconds() - chip.reset < kStartTime) {
    fail("a speaker's amplifier used before it has started, of speaker", speaker);
  }
  return chip;
}

// Whether the clocks of the two ports run, from the first of them.
constexpr uint64_t kPorts = 0x39b600000;
constexpr uint64_t kPortSize = 0x4000;
constexpr uint64_t kAdapters = 0x39b500000;
constexpr uint64_t kClock = 0x28e03c000;
uint32_t port(uint64_t offset) { return soundRegister(kPorts + offset); }
bool clocked() {
  auto pins = true;
  for (uint64_t base = 0; base < 2 * kPortSize; base += kPortSize) {
    pins = pins && ((port(base + 0x600) & 6) == 6) && (port(base + 0x604) == 0x100);
  }
  return pins && (soundRegister(kClock) >> 31) && soundRegister(kClock + 4) && (port(0) & 1) &&
         (port(0x100) & 1) && (port(0x104) == 1) && (port(0x108) == 127) && (port(0x10c) == 127);
}

// Stops the run if an amplifier that is turned on would be too loud, or would not show what it
// does.
void needSafe(const Chip &chip, uint32_t speaker) {
  const auto &has = chip.registers;
  if (!clocked()) {
    fail("a speaker's amplifier turned on without its clock, of speaker", speaker);
  }
  constexpr uint32_t kGain = 0x10; // 15 dB over a volt
  if (((has.at(0x03) & 0x3e) != kGain) || (has.at(0x1a) & 0xff)) {
    fail("a speaker's amplifier of another loudness than its protection takes it for,", has.at(3));
  }
  if (isTweeter(speaker) && ((has.at(0x04) & 7) != 6)) {
    fail("a tweeter's amplifier that lets low sounds through, of speaker", speaker);
  }
  if ((has.at(0x0c) != speaker * 0x11) || ((has.at(0x0a) & 0x3f) != 0x1e) ||
      ((has.at(0x09) & 0x3f) != 3) || ((has.at(0x08) & 0x2f) != 8)) {
    fail("a speaker's amplifier that does not take what it is sent as it is, of speaker", speaker);
  }
  if ((has.at(kPower) & 0x18) || ((has.at(0x0f) & 0x7f) != (0x40 | speaker * 4)) ||
      ((has.at(0x0e) & 0x7f) != (0x40 | (speaker * 4 + 2)))) {
    fail("a speaker's amplifier that does not show what it does, of speaker", speaker);
  }

  // The first of each side says nothing where the other side answers.
  if (speaker < 2) {
    auto zero =
        has.at(0x13d) | (has.at(0x13e) << 8) | (has.at(0x13f) << 16) | (has.at(0x140) << 24);
    if (!(has.at(0x145) & 0x80) || (zero != (speaker ? 0x0f0f0fu : 0xf0f0f0u))) {
      fail("nothing on the speakers' wire where the other side answers, of speaker", speaker);
    }
  }
}

void writeAmplifier(uint32_t speaker, const uint8_t *bytes, uint32_t length) {
  auto &chip = chipOf(speaker);
  if (length < 2) {
    return; // which register is read next
  }
  if (length != 2) {
    fail("more than one of an amplifier's registers written at once, from", bytes[0]);
  }
  if (!bytes[0]) {
    chip.page = bytes[1];
    return;
  }
  auto number = (chip.page << 8) | bytes[0];
  if ((number == kReset) && (bytes[1] & 1)) {
    auto since = chip.since;
    clear(&chip, sizeof(chip));
    chip.since = since;
    chip.reset = nanoseconds();
    chip.registers.set(kPower, 0x1a);
    chip.registers.set(0x03, 0x28);
    return;
  }
  if ((number != kPower) && (modeOf(chip) != kModeOff)) {
    fail("an amplifier's register written while it is on,", number);
  }
  auto was = modeOf(chip);
  chip.registers.set(number, bytes[1]);
  if (number == kPower) {
    if (modeOf(chip) != kModeOff) {
      needSafe(chip, speaker);
    }
    if (was == kModeOff) {
      chip.played = 0;
    }
  }
}

void readAmplifier(uint32_t speaker, const uint8_t *written, uint32_t count, uint8_t *into,
                   uint32_t wanted) {
  auto &chip = chipOf(speaker);
  if ((count != 1) || (wanted != 1)) {
    fail("an amplifier's registers read other than one at a time,", wanted);
  }
  into[0] = static_cast<uint8_t>(chip.registers.at((chip.page << 8) | written[0]));
}

// Left ones are at 0x38, 0x3a and 0x39 and the right ones at 0x3b, 0x3d and 0x3c.
uint32_t speakerAt(uint8_t device) {
  constexpr uint8_t kAt[] = {0, 4, 2, 1, 5, 3};
  return kAt[device - 0x38];
}
void take(uint8_t device, const uint8_t *bytes, uint32_t length) {
  writeAmplifier(speakerAt(device), bytes, length);
}
void give(uint8_t device, const uint8_t *written, uint32_t count, uint8_t *into, uint32_t wanted) {
  readAmplifier(speakerAt(device), written, count, into, wanted);
}

struct Bus {
  uint64_t base;
  DomainName domain;
  I2c controller;
};
constinit Bus Buses[] = {{0x39b044000, kI2c1, I2c(0x460, 94, 0x38, 3, take, give)},
                         {0x39b04c000, kI2c3, I2c(0x462, 98, 0x3b, 3, take, give)}};

Bus *busAt(uint64_t address) {
  for (auto &bus : Buses) {
    if ((address >= bus.base) && (address < bus.base + 0x4000)) {
      return &bus;
    }
  }
  return nullptr;
}

// Whether a unit moves samples, which has to be as the amplifiers take and give them: eight slots
// of 32 bits, six of them used, or sixteen of 16 bits, and twelve.
bool moves(uint64_t unit, uint64_t shape, uint32_t expected, uint64_t slots, uint32_t unused,
           uint64_t adapter, uint32_t words) {
  if ((port(unit) & 3) != 1) {
    return false;
  }
  if (!clocked()) {
    fail("the speakers' port on without its clocks, at", kPorts + unit);
  }
  if (((port(unit + shape) & 0x70fff) != expected) || (port(unit + slots) != ~0u) ||
      (port(unit + slots + 4) != unused) || (soundRegister(kAdapters + adapter) != words)) {
    fail("the speakers' port set up as the amplifiers are not, at", kPorts + unit);
  }
  return true;
}

int16_t part(int32_t sample, int32_t factor) {
  auto value = (int64_t{sample} * factor) >> 16;
  return static_cast<int16_t>((value > 32767) ? 32767 : (value < -32768) ? -32768 : value);
}
} // namespace

bool speakersWanted() {
  Wanted = Wanted || drivesHighSince(kRunPin);
  return Wanted;
}

bool isAmplifierBus(uint64_t address) { return busAt(address); }

uint32_t readAmplifierBus(uint64_t address) {
  auto &bus = *busAt(address);
  needPower(bus.domain, address);
  return bus.controller.read(address - bus.base);
}

void writeAmplifierBus(uint64_t address, uint32_t value) {
  auto &bus = *busAt(address);
  needPower(bus.domain, address);
  bus.controller.write(address - bus.base, value);
}

bool speakersPlay() {
  return moves(0x300, 0x4, 0x10107, 0xc, ~0x3fu, 0x0000, 0x404040) && (port(0x608) == 1) &&
         (port(kPortSize + 0x608) == 1) && (port(0x600) & 8) && (port(kPortSize + 0x600) & 8);
}

bool speakersMeasure() {
  return moves(0x400, 0x8, 0x1004f, 0x10, ~0xfffu, 0x4000, 0x405050) && (port(0x404) == 3);
}

void playSpeakers(const uint32_t *samples, uint32_t frames) {
  // Until it has measured for a tenth of a second, an amplifier gets a tenth of full scale.
  constexpr uint64_t kUnknown = 4800;
  constexpr int32_t kCareful = 3278;

  // Once what an amplifier measures is wrong, it gets no more than a second of anything loud.
  constexpr int32_t kLoud = 1000;
  constexpr uint32_t kPatience = 48000;
  auto runs = drivesHighSince(kRunPin) != 0;
  for (uint32_t frame = 0; frame < frames; ++frame) {
    auto &line = Line[(LineFirst + LineCount) % kLine];
    for (uint32_t i = 0; i < kSpeakers; ++i) {
      auto sample = static_cast<int32_t>(samples[frame * kSpeakers + i]) >> 16;
      auto &chip = Chips[i];
      auto plays =
          runs && (chip.since == drivesHighSince(kRunPin)) && (modeOf(chip) == kModePlaying);
      if (plays && (chip.played++ < kUnknown) && ((sample > kCareful) || (sample < -kCareful))) {
        fail("a speaker played loudly before anything was measured, speaker", i);
      }
      if (plays && Broken && ((sample > kLoud) || (sample < -kLoud))) {
        if (++LoudSinceBroken[i] > kPatience) {
          fail("a speaker still played whose measurements are wrong, speaker", i);
        }
      }
      line[i] = static_cast<int16_t>((plays && !Broken) ? sample : 0);
    }
    if (LineCount < kLine) {
      ++LineCount;
    }
  }
}

// Its current is what the voltage makes of 3.6 ohms. At full scale they are 3.75 A and 14 V.
void measureSpeakers(uint32_t *samples, uint32_t frames, uint64_t) {
  constexpr int32_t kVolts = 37228;
  constexpr int32_t kAmps = 67963;
  auto *measured = reinterpret_cast<int16_t *>(samples);
  for (uint32_t frame = 0; frame < frames; ++frame) {
    for (uint32_t i = 0; i < kSpeakers; ++i) {
      auto volts = LineCount ? part(Line[LineFirst][i], kVolts) : int16_t{0};
      measured[(frame * kSpeakers + i) * 2] = part(volts, kAmps);
      measured[(frame * kSpeakers + i) * 2 + 1] = volts;
    }
    if (LineCount) {
      LineFirst = (LineFirst + 1) % kLine;
      --LineCount;
    }
  }
}

void breakSpeakers() { Broken = true; }
} // namespace desktop::macmodel
