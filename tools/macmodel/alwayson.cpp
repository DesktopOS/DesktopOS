/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the always-on processor
 *   Desktop Tools
 **********************************************************/
#include "alwayson.h"

#include "admac.h"
#include "coprocessor.h"
#include "dart.h"
#include "monitor.h"
#include "rings.h"

namespace desktop::macmodel {
namespace {
bool within(uint64_t address, uint64_t base, uint64_t size) {
  return (address >= base) && (address < base + size);
}

constexpr uint32_t letters(const char (&name)[5]) {
  return (uint32_t{static_cast<uint8_t>(name[0])} << 24) |
         (uint32_t{static_cast<uint8_t>(name[1])} << 16) |
         (uint32_t{static_cast<uint8_t>(name[2])} << 8) | static_cast<uint8_t>(name[3]);
}

/**********************************************************
 *   Its memory
 *
 *   Only what says where its arguments are and the arguments are there: names, each with a size and
 *   a value, one after the other without regard to where a word begins.
 **********************************************************/

constexpr uint64_t kMemory = 0x293c00000;
constexpr uint64_t kMemorySize = 0x250000;
constexpr uint64_t kArgumentsAt = 0x22c;
constexpr uint64_t kArguments = 0xc9bb8;

#pragma pack(push, 1)
template <typename Value> struct Argument {
  uint32_t name;
  uint32_t size = sizeof(Value);
  Value value;
};
struct Arguments {
  Argument<uint64_t> other{.name = letters("STKG"), .value = 0x1122334455667788};
  Argument<uint64_t> clock{.name = letters("EC0p"), .value = 1};
  Argument<uint8_t> calibrated{.name = letters("nCal"), .value = 1};
  Argument<uint32_t> unit{.name = letters("alig"), .value = 0x80};
  Argument<uint32_t> tested{.name = letters("AOPt"), .value = 1};
  Argument<uint32_t> last{.name = letters("TTTM"), .value = 0x99aabbcc};
};
#pragma pack(pop)
union Words {
  Arguments arguments = {};
  uint32_t words[(sizeof(Arguments) + 3) / 4];
};
constinit Words Given;

uint32_t *wordAt(uint64_t offset) {
  auto index = (offset - kArguments) / 4;
  if (!within(offset, kArguments, sizeof(Given)) || (offset % 4)) {
    fail("the always-on processor's memory used where nothing is, at", offset);
  }
  return &Given.words[index];
}

void checkArguments() {
  const Arguments fresh;
  auto arguments = Given.arguments;
  if ((arguments.clock.value != 0x20000) || arguments.calibrated.value ||
      (arguments.unit.value != 64) || arguments.tested.value ||
      (arguments.other.value != fresh.other.value) || (arguments.last.value != fresh.last.value)) {
    fail("the always-on processor started with other arguments than it takes, with a unit of",
         arguments.unit.value);
  }
}

/**********************************************************
 *   What it reaches
 **********************************************************/

constexpr uint64_t kUnit = 0x293808000;
constexpr uint64_t kUnitSize = 0x4000;
constexpr uint32_t kOwnStream = 0;
constexpr uint32_t kDmaStream = 7;
constinit Dart Unit(0x255);

void reach(uint32_t stream, uint64_t address, void *own, uint64_t size, bool write) {
  for (auto *to = static_cast<uint8_t *>(own); size;) {
    uint64_t physical = 0;
    if (!Unit.translate(stream, address, physical)) {
      fail("the always-on processor sent to memory it does not reach, at", address);
    }
    auto part = Dart::kPageSize - address % Dart::kPageSize;
    part = (size < part) ? size : part;
    auto *memory = memoryAt(physical, part);
    write ? copy(memory, to, part) : copy(to, memory, part);
    address += part;
    to += part;
    size -= part;
  }
}
void reachFromItself(uint64_t address, void *own, uint64_t size, bool write) {
  reach(kOwnStream, address, own, size, write);
}
void reachFromDma(uint64_t address, void *own, uint64_t size, bool write) {
  reach(kDmaStream, address, own, size, write);
}

uint8_t *logAt(uint64_t address, uint64_t size) {
  uint64_t physical = 0;
  for (uint64_t at = 0; at < size; at += Dart::kPageSize) {
    uint64_t each = 0;
    if (!Unit.translate(kOwnStream, address + at, each) || (at && (each != physical + at))) {
      fail("the always-on processor given memory it does not reach, at", address + at);
    }
    physical = at ? physical : each;
  }
  return static_cast<uint8_t *>(memoryAt(physical, size));
}

/**********************************************************
 *   Its services
 *
 *   One endpoint has a service nobody asks anything of, and one that for sound. What that is told
 *   has to be what it was told on a Mac, in the same order.
 **********************************************************/

constexpr uint32_t kOtherEndpoint = 0x20;
constexpr uint32_t kSoundEndpoint = 0x27;
constexpr uint32_t kSoundChannel = 2;

#pragma pack(push, 1)
struct Header {
  uint8_t version;
  uint16_t sequence;
  uint8_t reserved0[5];
  uint64_t time;
  uint32_t length;
  uint8_t bodyVersion;
  uint8_t category;
  uint16_t subject;
  uint16_t tag;
  uint8_t reserved1[10];
  uint32_t inlineLength;
};
static_assert(sizeof(Header) == 40);

struct Announcement {
  char name[20];
  uint32_t reserved0;
  uint32_t result;
  uint32_t reserved1;
  uint32_t channel;
  uint32_t reserved2[2];
};

// What both kinds of call begin with, and each of them.
struct Call {
  uint32_t reserved0;
  uint32_t all;
  uint32_t function;
  uint32_t reserved1[5];
};
struct Attach {
  Call call;
  uint64_t length;
  uint32_t part;
  uint32_t reserved;
};
struct Set {
  Call call;
  uint32_t length;
  uint32_t reserved;
  uint32_t part;
  uint32_t property;
  uint32_t size;
};
struct State {
  uint32_t part;
  uint32_t number;
  uint32_t reserved0[3];
  uint32_t state;
  uint32_t on;
  uint32_t reserved1[5];
};
#pragma pack(pop)

// What it is told first, in order: a part, and a property with its size, or none for the part
// alone.
constexpr uint32_t kCapsules = letters("pdm0");
constexpr uint32_t kAwake = letters("hpai");
constexpr uint32_t kAsleep = letters("lpai");
constexpr struct {
  uint32_t part;
  uint32_t property;
  uint32_t size;
} kSetUp[] = {
    {kCapsules, 0, 0},  {kAwake, 0, 0},        {kAsleep, 0, 0},
    {kAsleep, 301, 16}, {kCapsules, 200, 632}, {kCapsules, 210, 496},
};
constexpr uint32_t kSteps = sizeof(kSetUp) / sizeof(kSetUp[0]);
constexpr uint32_t kPower = 202;

// Then the states the microphones go through, around and around, and whether each is told that they
// are on.
constexpr struct {
  uint32_t state;
  uint32_t on;
} kStates[] = {
    {letters("idle"), 0}, {letters("pw1 "), 0}, {letters("pwrd"), 1}, {letters("pw1 "), 1}};
constexpr uint32_t kOn = 2;

uint32_t Step;
uint32_t Turn;
uint32_t Turns;
uint16_t Sequence;

bool hears() { return Turn == kOn; }

void say(uint32_t endpoint, uint64_t message);
void begin(Rings &endpoint);
void take(Rings &endpoint, const Rings::Entry &entry);
constexpr Rings::Host kHost = {reachFromItself, say, begin, take};
constexpr uint32_t kMagic = 0x20504f41;
constinit Rings Other(kOtherEndpoint, kMagic, kHost);
constinit Rings Sound(kSoundEndpoint, kMagic, kHost);

void hearSound(uint64_t message) { Sound.hear(message); }
void hearOther(uint32_t, uint64_t message) { Other.hear(message); }
constinit Coprocessor Itself(0x249, logAt, hearSound, kSoundEndpoint, 1u << (kOtherEndpoint - 32),
                             hearOther);

void say(uint32_t endpoint, uint64_t message) { Itself.say(endpoint, message); }

void put(Rings &endpoint, uint32_t channel, uint8_t category, uint16_t subject, uint16_t tag,
         const void *payload, uint32_t length) {
  Header header = {};
  header.version = 2;
  header.sequence = Sequence++;
  header.length = length;
  header.bodyVersion = 2;
  header.category = category;
  header.subject = subject;
  header.tag = tag;
  endpoint.put(channel, 0, &header, sizeof(header), payload, length);
}

void begin(Rings &endpoint) {
  auto sound = &endpoint == &Sound;
  Announcement announcement = {};
  copy(announcement.name, sound ? "aop-audio" : "SPUApp", sound ? 9 : 6);
  announcement.channel = sound ? kSoundChannel : 1;
  put(endpoint, 0, 0, 0xc0, 0, &announcement, sizeof(announcement));
}

void hearCall(const uint8_t *bytes, uint32_t length) {
  constexpr uint32_t kAttach = 0xc3000002;
  constexpr uint32_t kSet = 0xc3000005;
  Call call = {};
  copy(&call, bytes, sizeof(call));
  if (call.reserved0 || (call.all != ~0u) ||
      ((call.function != kAttach) && (call.function != kSet))) {
    fail("the always-on processor called for what it does not do,", call.function);
  }
  if (call.function == kAttach) {
    Attach attach;
    copy(&attach, bytes, sizeof(attach));
    if ((Step >= kSteps) || kSetUp[Step].property || (attach.part != kSetUp[Step].part) ||
        (length != sizeof(attach)) || (attach.length != 0x2c)) {
      fail("the always-on processor given a part of its sound out of turn,", attach.part);
    }
    ++Step;
    return;
  }

  Set set;
  copy(&set, bytes, sizeof(set));
  if ((length != sizeof(set) + set.size) || (set.length != set.size + 0x30)) {
    fail("the always-on processor told a property of another length than it says,", length);
  }
  if (Step < kSteps) {
    const auto &step = kSetUp[Step];
    if ((set.part != step.part) || (set.property != step.property) || (set.size != step.size)) {
      fail("the always-on processor told a property out of turn,", set.property);
    }
    ++Step;
    return;
  }
  State state;
  copy(&state, bytes + sizeof(set), sizeof(state));
  auto next = (Turn + 1) % 4;
  if ((set.part != kAwake) || (set.property != kPower) || (set.size != sizeof(state)) ||
      (state.part != kAwake) || (state.number != ++Turns) || (state.state != kStates[next].state) ||
      (state.on != kStates[next].on)) {
    fail("the microphones turned another way than they go,", state.state);
  }
  Turn = next;
}

void take(Rings &endpoint, const Rings::Entry &entry) {
  Header header;
  copy(&header, entry.bytes, sizeof(header));
  if ((&endpoint != &Sound) || entry.kind || (entry.channel != kSoundChannel) ||
      (entry.length != sizeof(header) + header.length) || (header.length < sizeof(Attach)) ||
      (header.category != 0x10) || (header.subject != 0x20) || !header.tag) {
    fail("the always-on processor's services sent what they do not expect, on channel",
         entry.channel);
  }
  hearCall(entry.bytes + sizeof(header), header.length);
  constexpr uint32_t kGood = 0;
  put(endpoint, entry.channel, 0x20, 0x84, header.tag, &kGood, sizeof(kGood));
}

/**********************************************************
 *   The DMA controller
 **********************************************************/

constexpr uint64_t kDma = 0x293980000;
constexpr uint64_t kDmaSize = 0x34000;

// Every microphone hears a quiet tone of 480 Hz, 0.01 either way as a number in floating point.
void makeVoice(uint32_t *samples, uint32_t frames, uint64_t frame) {
  for (uint32_t i = 0; i < frames; ++i) {
    for (uint32_t microphone = 0; microphone < 3; ++microphone) {
      samples[i * 3 + microphone] = ((frame + i) % 100 < 50) ? 0x3c23d70au : 0xbc23d70au;
    }
  }
}

constinit Admac
    Dma(0x258, 2, reachFromDma,
        {.number = 1, .frameBytes = 12, .together = 2, .moves = hears, .make = makeVoice});

// It has power from when they are on until they are off, and a machine whose processor uses a
// register without power stops.
void checkPower(uint64_t address) {
  if ((Turn != kOn) && (Turn != kOn + 1)) {
    fail("the microphones' DMA controller used while they are off, at", address);
  }
}

/**********************************************************
 *   Registers
 **********************************************************/

constexpr uint64_t kProcessor = 0x293400000;
constexpr uint64_t kProcessorSize = 0x6c000;
constexpr uint64_t kControl = kProcessor + 0x44;
constexpr uint64_t kMailbox = 0x293408000;
constexpr uint32_t kRun = 1u << 4;
} // namespace

bool isAlwaysOn(uint64_t address) {
  return within(address, kMemory, kMemorySize) || within(address, kProcessor, kProcessorSize) ||
         within(address, kUnit, kUnitSize) || within(address, kDma, kDmaSize);
}

uint64_t readAlwaysOn(uint64_t address, bool wide) {
  checkMailWidth(address, kMailbox, wide);
  if (within(address, kMailbox, 0x4000)) {
    return Itself.readMailbox(address - kMailbox);
  }
  if (within(address, kUnit, kUnitSize)) {
    return Unit.read(address - kUnit);
  }
  if (within(address, kDma, kDmaSize)) {
    checkPower(address);
    return Dma.read(address - kDma);
  }
  if (address == kControl) {
    return Itself.running() ? kRun : 0;
  }
  switch (address) {
  case kMemory + kArgumentsAt:
    return kArguments;
  case kMemory + kArgumentsAt + 4:
    return sizeof(Arguments);
  default:
    return *wordAt(address - kMemory);
  }
}

void writeAlwaysOn(uint64_t address, uint64_t value, bool wide) {
  checkMailWidth(address, kMailbox, wide);
  auto word = static_cast<uint32_t>(value);
  if (within(address, kMailbox, 0x4000)) {
    Itself.writeMailbox(address - kMailbox, value);
  } else if (within(address, kUnit, kUnitSize)) {
    Unit.write(address - kUnit, word);
  } else if (within(address, kDma, kDmaSize)) {
    checkPower(address);
    Dma.write(address - kDma, word);
  } else if (address == kControl) {
    if (word != kRun) {
      fail("the always-on processor's control register told", word);
    }
    checkArguments();
    Itself.run(true);
  } else {
    *wordAt(address - kMemory) = word;
  }
}

uint64_t advanceMicrophones(uint64_t now) {
  // They stay on until the DMA controller has stopped, and it starts once they are on.
  if (Dma.runs(1) && ((Turn != kOn) && (Turn != kOn + 1))) {
    fail("the microphones' DMA controller started while they are off, in state", Turn);
  }
  return Dma.advance(now);
}
} // namespace desktop::macmodel
