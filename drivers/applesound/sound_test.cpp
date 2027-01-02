/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Mac's sound hardware, test
 *   Desktop Drivers
 **********************************************************/
// The clock, the ports and the DMA controller of a Mac's sound against registers that are not
// there, on the build machine, and what the codec and the speakers' amplifiers are told.
#include "../admac/admac.h"
#include "../admac/recording.h"
#include "../speakers/machines.h"
#include "amplifier.h"
#include "clock.h"
#include "codec.h"
#include "port.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace desktop {
namespace {
int failures = 0;

void check(const std::string &what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what.c_str());
    ++failures;
  }
}

// Registers that keep what is written, and the order it was written in.
struct Kept : drivers::RegisterBlock {
  struct Write {
    size_t at;
    uint32_t value;
  };
  std::map<size_t, uint32_t> values;
  std::vector<Write> writes;

  uint32_t read(size_t at) override { return values[at]; }
  void write(size_t at, uint32_t value) override {
    values[at] = value;
    writes.push_back({at, value});
  }
};

// The state a divider's register reaches in one step, and how many it takes to reach `state`.
uint32_t stepsTo(uint32_t state) {
  uint32_t value = 0x7ff;
  for (uint32_t left = 0x7ff; left; --left) {
    value = (value >> 1) ^ ((value & 1) ? 0x500 : 0);
    if (value == state) {
      return left;
    }
  }
  return 0;
}

void clocks() {
  using namespace apple_sound;
  constexpr uint64_t kClock = 1'068'000'000;
  for (uint32_t wanted : {3'072'000u, 2'822'400u, 6'144'000u, 12'288'000u}) {
    auto found = divide(kClock, wanted);
    check("a clock there is", found.has_value());
    if (!found) {
      continue;
    }
    // The divider takes one of two lengths each time, as often as keeps the error between them.
    auto halves = (stepsTo(found->divider >> 2) + 2) * 4 + (found->divider & 3);
    auto shorter = static_cast<double>(found->shortfall);
    auto longer = -static_cast<double>(static_cast<int32_t>(found->excess));
    check("its two parts", (shorter >= 0) && (longer > 0));
    auto average = halves + shorter / (shorter + longer);
    check("the frequency it comes to", std::abs(2.0 * kClock / average - wanted) < 0.01);
  }
  check("none", !divide(kClock, 0));
  check("one too low", !divide(kClock, 1000));
  check("one too high", !divide(kClock, 500'000'000));

  Kept registers;
  auto division = divide(kClock, 3'072'000);
  startClock(registers, 2, *division);
  check("it is off while it is set", (registers.writes.size() == 5) &&
                                         (registers.writes[0].at == 0x8000) &&
                                         !registers.writes[0].value);
  check("and then runs", registers.values[0x8000] == 0x80000000);
  check("as it was told", (registers.values[0x8004] == division->divider) &&
                              (registers.values[0x800c] == division->excess));
  stopClock(registers, 2);
  check("until it is stopped", !registers.values[0x8000]);
}

void ports() {
  using namespace apple_sound;
  Kept registers;
  Kept adapters;
  uint32_t waited = 0;
  auto resets = 0;
  Wire wire{.frameBits = 64, .play = {2, 32, 2}, .record = {2, 32, 2}, .pins = 1 << 2};
  Port port(registers, adapters, 2, wire, [&](uint32_t microseconds) {
    waited += microseconds;
    for (size_t unit : {0x8300, 0x8400}) {
      // A unit's reset ends by itself.
      if (registers.values[unit] & 2) {
        check("a unit is reset while it follows no port",
              (registers.values[unit + ((unit == 0x8300) ? 4 : 8)] >> 16) == 7);
        registers.values[unit] &= ~2u;
        ++resets;
      }
    }
  });
  check("the channels of its DMA controller",
        (port.channel(Direction::kPlay) == 8) && (port.channel(Direction::kRecord) == 11));
  port.startClocks();
  check("a frame is 32 bits high and 32 low",
        (registers.values[0x8108] == 31) && (registers.values[0x810c] == 31));
  check("its own clock, on its own pins",
        (registers.values[0x8104] == 3) && (registers.values[0x8604] == 0x300) &&
            (registers.values[0x8600] == 6) && (registers.values[0x8000] == 1));

  port.prepare(Direction::kPlay);
  check("the unit that plays", registers.values[0x8304] == 0x37101);
  check("two slots from the first bit", (registers.values[0x8308] == 1) &&
                                            (registers.values[0x8310] == 0xfffffffc) &&
                                            (registers.values[0x8318] == 0xfffffffc));
  check("its words on the port's pins",
        (registers.values[0x8608] == 0x10) && (registers.values[0x8600] == 0xe));
  check("two words a frame", adapters.values[0x10000] == 0x204040);
  check("nothing goes through yet", !registers.values[0x8300]);
  port.start(Direction::kPlay);
  check("until it starts", registers.values[0x8300] == 1);

  port.prepare(Direction::kRecord);
  check("the unit that records",
        (registers.values[0x8408] == 0x3b101) && (registers.values[0x8404] == 4) &&
            (registers.values[0x840c] == 1) && (registers.values[0x8414] == 0xfffffffc) &&
            (adapters.values[0x14000] == 0x204040));
  check("each was reset and given time", (resets == 2) && (waited == 300));

  port.quiet();
  check("everything off", !(registers.values[0x8300] & 1) && !(registers.values[0x8400] & 1) &&
                              !registers.values[0x8600] && !registers.values[0x8000] &&
                              !registers.values[0x8100]);
  for (const auto &write : registers.writes) {
    check("no other port's registers", (write.at >= 0x8000) && (write.at < 0xc000));
  }
}

// Six speakers on the pins of two ports, in frames of eight slots, who answer in twelve of sixteen.
void speakerPorts() {
  using namespace apple_sound;
  Kept registers;
  Kept adapters;
  Wire wire{.frameBits = 256, .play = {8, 32, 6}, .record = {16, 16, 12}, .pins = 0b11};
  Port port(registers, adapters, 0, wire, [](uint32_t) {});
  check("the channels of the first port",
        (port.channel(Direction::kPlay) == 0) && (port.channel(Direction::kRecord) == 3));
  port.startClocks();
  check("a frame is 128 bits high and 128 low",
        (registers.values[0x108] == 127) && (registers.values[0x10c] == 127));
  port.prepare(Direction::kPlay);
  port.prepare(Direction::kRecord);
  for (size_t pins : {0x600, 0x4600}) {
    check("one clock and the same words on the pins of both",
          (registers.values[pins] == 0xe) && (registers.values[pins + 4] == 0x100) &&
              (registers.values[pins + 8] == 1));
  }
  check("eight slots of 32 bits", registers.values[0x304] == 0x17107);
  check("of which six are played",
        (registers.values[0x310] == ~0x3fu) && (registers.values[0x318] == ~0xffu));
  check("sixteen slots of 16 bits", registers.values[0x408] == 0x1b04f);
  check("of which twelve are kept, from both",
        (registers.values[0x414] == ~0xfffu) && (registers.values[0x404] == 0b11));
  check("four words at a time",
        (adapters.values[0] == 0x404040) && (adapters.values[0x4000] == 0x405050));
  port.quiet();
  check("everything off", !(registers.values[0x300] & 1) && !(registers.values[0x400] & 1) &&
                              !registers.values[0x600] && !registers.values[0x4600] &&
                              !registers.values[0] && !registers.values[0x100]);
  for (const auto &write : registers.writes) {
    check("no register of the other ports", write.at < 0x8000);
  }

  // A place of its own for what comes back, whose samples have 16 bits.
  admac::Channel channel(registers, 3, 1, 1);
  channel.prepare(admac::Frame::kFour, admac::Word::k16);
  check("words of 16 bits, four at a time", registers.values[0x8640] == 0x21);
  check("the second place", registers.values[0x8650] == 0x8000800);
  check("as many samples ahead", registers.values[0x8654] == 0x600030);
  registers.values[0x98] = 8192;
  check("how many places there are", admac::placesToMemory(registers) == 4);
}

// What each amplifier is told.
void amplifiers() {
  using namespace apple_sound;
  const auto &machine = speakers::kJ316;
  check("the computer it is for", speakers::machineFor("dt:apple,j316s") == &machine);
  check("and no other", !speakers::machineFor("dt:apple,j314s"));
  uint32_t zeros[2] = {};
  for (size_t speaker = 0; speaker < machine.speakers.size(); ++speaker) {
    const auto &which = machine.speakers[speaker];
    std::map<unsigned, uint8_t> chip;
    auto settings = amplifier::vital(machine, speaker);
    auto others = amplifier::others(machine, speaker);
    settings.insert(settings.end(), others.begin(), others.end());
    for (const auto &setting : settings) {
      check("a value within its mask", !(setting.value & ~setting.mask));
      check("no register twice", !chip.contains((setting.page << 8) | setting.address));
      chip[(setting.page << 8) | setting.address] = setting.value;
    }
    check("it is off", (chip[0x02] & 3) == 2);
    check("it stays off after a fault", chip.contains(0x06) && !(chip[0x06] & 0x30));

    // 11 dB over a volt, and half of one for each step.
    check("as loud as its protection thinks", 11 + (chip[0x03] >> 1) * 0.5 == machine.gain);
    check("what it leaves out", chip[0x04] == ((which.range == speakers::Range::kHigh) ? 6 : 2));
    check("its slot", chip[0x0c] == speaker * 0x11);
    check("where it answers",
          (chip[0x0e] == (0x40 | which.volts * 2)) && (chip[0x0f] == (0x40 | which.amps * 2)));
    if (chip[0x145]) {
      zeros[which.side] = chip[0x13d] | (chip[0x13e] << 8) | (chip[0x13f] << 16) |
                          (static_cast<uint32_t>(chip[0x140]) << 24);
    }
  }
  // What is opened has to be shut again, and neither its volume nor its slots may change.
  check("the page that is opened is shut at the end",
        (amplifier::sequence().back().page == 0xfd) &&
            (amplifier::sequence().back().address == 0x0d) && !amplifier::sequence().back().value);
  for (const auto &setting : amplifier::sequence()) {
    check("only what is not documented", setting.page > 1);
  }
  check("one of each side says nothing where the other side answers",
        (zeros[0] == 0xf0f0f0) && (zeros[1] == 0x0f0f0f));
}

// A controller with one channel's queues.
struct Controller : Kept {
  explicit Controller(unsigned channel)
      : base(0x8000 + channel * 0x200),
        queue(0x10000 + (channel / 2) * 4 + (channel & 1) * 0x4000) {}

  size_t base;
  size_t queue;
  std::vector<uint32_t> words;
  size_t reports = 0;

  uint32_t read(size_t at) override {
    if (at == base + 0x70) {
      return (words.size() >= 16) ? 1u << 9 : 0;
    }
    if (at == base + 0x74) {
      return reports ? 0 : 1u << 8;
    }
    if (at == queue + 0x100) {
      check("a report there is", reports);
      --reports;
      return 0;
    }
    return Kept::read(at);
  }

  void write(size_t at, uint32_t value) override {
    if (at == queue) {
      words.push_back(value);
      return;
    }
    // Writing a bit of the status clears it.
    if (at == base + 0x14) {
      values[at] &= ~value;
      return;
    }
    Kept::write(at, value);
  }

  void finish(size_t pieces) {
    reports += pieces * 4;
    words.erase(words.begin(), words.begin() + static_cast<long>(pieces * 4));
    values[base + 0x14] |= 1;
  }
};

void channels() {
  check("which interrupt is connected",
        admac::connectedOutput(std::vector<uint32_t>{0, 0, 19, 0, 0, 600, 4, 0}) == 2u);
  check("or none", !admac::connectedOutput(std::vector<uint32_t>{0, 0, 0, 0}));
  for (unsigned number : {8u, 11u}) {
    Controller controller(number);
    admac::Channel channel(controller, number, 1);
    channel.prepare(admac::Frame::kTwo);
    auto base = controller.base;
    check("words of 32 bits, two at a time", controller.values[base + 0x40] == 0x12);
    check("its memory and how much of it to fill",
          (controller.values[base + 0x50] == 0x8000000) &&
              (controller.values[base + 0x54] == 0xc00060));
    check("the interrupt that is connected",
          (controller.values[base + 0x24] == 0x41) && !controller.values[base + 0x20]);
    for (auto piece = 0u; piece < admac::kMostQueued; ++piece) {
      check("room for a piece", channel.give(0x1'0000'4000 + piece * 0x600, 0x600));
    }
    check("and then none", !channel.give(0, 0x600));
    check("what it is given", (controller.words.size() == 16) && (controller.words[4] == 0x4600) &&
                                  (controller.words[5] == 1) && (controller.words[6] == 0x600) &&
                                  (controller.words[7] == 0x10000));
    channel.start();
    check("it is started", controller.values[(number & 1) ? 0x8 : 0x0] == 1u << (number / 2));

    check("nothing done yet", !channel.look().done);
    controller.finish(1);
    auto progress = channel.look();
    check("one done", (progress.done == 1) && !progress.failed);
    check("is told once", !channel.look().done && !controller.values[base + 0x14]);
    check("and leaves room", channel.give(0, 0x600));
    controller.finish(3);
    check("several at once", channel.look().done == 3);
    controller.values[base + 0x14] = 1u << 6;
    check("something wrong", channel.look().failed);
    channel.stop();
    check("it is stopped", (controller.values[(number & 1) ? 0xc : 0x4] == 1u << (number / 2)) &&
                               !controller.values[base + 0x24]);
  }
}

// Pieces of 480 frames, which are 10 ms each, whose bytes say which piece they are.
void recordings() {
  constexpr uint32_t kFrames = 480;
  constexpr uint32_t kSize = kFrames * 8;
  constexpr uint64_t kAddress = 0x80000000;
  constexpr uint32_t kPieces = admac::Recording::kPieces;
  std::vector<uint8_t> memory(size_t{kPieces} * kSize);
  for (uint32_t piece = 0; piece < kPieces; ++piece) {
    memory[size_t{piece} * kSize] = static_cast<uint8_t>(piece);
  }
  Kept registers;
  admac::Channel channel(registers, 1, 2);
  admac::Recording recording(channel, admac::Frame::kTwo, 8, 48000);
  auto given = [&] {
    std::vector<uint32_t> addresses;
    unsigned word = 0;
    for (const auto &write : registers.writes) {
      if ((write.at == 0x14000) && (word++ % 4 == 0)) {
        addresses.push_back((write.value - static_cast<uint32_t>(kAddress)) / kSize);
      }
    }
    registers.writes.clear();
    return addresses;
  };
  using Pieces = std::vector<uint32_t>;
  recording.start(memory.data(), kAddress, kFrames, 1'000'000);
  check("every piece is given", given() == Pieces{0, 1, 2, 3});

  Pieces which;
  std::vector<uint64_t> times;
  std::vector<uint64_t> lost;
  auto arrive = [&](uint32_t pieces, uint64_t now) {
    which.clear();
    times.clear();
    lost.clear();
    recording.arrived(pieces, now, [&](const admac::Recording::Piece &piece) {
      which.push_back(*piece.bytes);
      times.push_back(piece.time);
      lost.push_back(piece.lost);
    });
  };
  using Numbers = std::vector<uint64_t>;
  arrive(1, 1'010'100);
  check("the first", (which == Pieces{0}) && (times == Numbers{1'000'100}) &&
                         (lost == Numbers{0}) && (given() == Pieces{0}));
  arrive(3, 1'040'200);
  check("some at once", (which == Pieces{1, 2, 3}) &&
                            (times == Numbers{1'010'200, 1'020'200, 1'030'200}) &&
                            (lost == Numbers{0, 0, 0}) && (given() == Pieces{1, 2, 3}));
  arrive(1, 1'058'000);
  arrive(2, 1'070'300);
  check("late to look", (which == Pieces{1, 2}) && (lost == Numbers{0, 0}));
  arrive(3, 1'170'300);
  check("too late for some", (which == Pieces{3, 0, 1}) && (lost == Numbers{3360, 0, 0}) &&
                                 (recording.progressed() == 1'170'300));
  arrive(1, 1'180'300);
  check("once", (which == Pieces{2}) && (lost == Numbers{0}));
  recording.start(memory.data(), kAddress, kFrames, 2'000'000);
  arrive(1, 2'090'000);
  check("a slow start", (which == Pieces{0}) && (lost == Numbers{0}));
}

// The registers a list of steps leaves, over what they were.
void apply(std::map<uint16_t, uint8_t> &chip, std::span<const apple_sound::codec::Step> steps) {
  for (const auto &step : steps) {
    check("a value within its mask", !(step.value & ~step.mask));
    auto &value = chip[step.address];
    value = static_cast<uint8_t>((value & ~step.mask) | step.value);
  }
}

void codecs() {
  using namespace apple_sound::codec;
  std::map<uint16_t, uint8_t> chip;
  apply(chip, kSetUp);
  check("only the tip of a plug is told of", chip[kPlugEventsOff] == 3);
  check("muted and without power", !chip[0x3000] && !chip[0x1801]);
  auto idle = chip;

  apply(chip, kSense);
  check("a microphone's power while it is looked for", (chip[0x1474] & 0x06) == 0x06);
  apply(chip, kSensedHeadphones);
  check("and none for headphones", (chip[0x1474] & 0x06) == 0x02);
  apply(chip, kSense);
  apply(chip, kSensedHeadset);
  check("but for a headset", ((chip[0x1474] & 0x06) == 0x06) && !chip[kPlugEventsOff]);
  apply(chip, kUnplugged);
  check("a plug that is out again leaves nothing on",
        ((chip[0x1474] & 0x06) == 0x02) && (chip[0x1812] == idle[0x1812]) &&
            (chip[0x1811] == idle[0x1811]) && (chip[kPlugEventsOff] == 3));

  auto before = chip;
  for (auto steps : {std::span<const Step>(kPowerOn), std::span<const Step>(kPlayOn),
                     std::span<const Step>(kClockOn), std::span<const Step>(kClockUse),
                     std::span<const Step>(kUnmute)}) {
    apply(chip, steps);
  }
  check("playing", (chip[0x1801] == 0x70) && (chip[0x3000] == 1) && (chip[0x0600] == 0x0b));
  apply(chip, kRecordOn);
  check("and recording", chip[0x1801] == 0x78);
  apply(chip, kRecordOff);
  for (auto steps : {std::span<const Step>(kMute), std::span<const Step>(kClockOff),
                     std::span<const Step>(kPlayOff), std::span<const Step>(kPowerOff)}) {
    apply(chip, steps);
  }
  for (auto address : {0x1801, 0x3000, 0x0600, 0x0603, 0x0800, 0x5000, 0x5020, 0x5024}) {
    check("everything off again",
          chip[static_cast<uint16_t>(address)] == before[static_cast<uint16_t>(address)]);
  }
  check("the jack", (tipOf(0x0c) == Contact::kTouched) && (ringOf(0x0c) == Contact::kOpen) &&
                        hasMicrophone(0x02) && !hasMicrophone(0x03) && !hasMicrophone(0x00));
}
} // namespace
} // namespace desktop

int main() {
  desktop::clocks();
  desktop::ports();
  desktop::speakerPorts();
  desktop::amplifiers();
  desktop::channels();
  desktop::recordings();
  desktop::codecs();
  if (desktop::failures) {
    return 1;
  }
  std::printf("A Mac's sound hardware: every check passed.\n");
  return 0;
}
