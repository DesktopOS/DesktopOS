/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the headphone jack
 *   Desktop Tools
 **********************************************************/
#include "sound.h"

#include "admac.h"
#include "alwayson.h"
#include "dart.h"
#include "i2c.h"
#include "input.h"
#include "monitor.h"
#include "phy.h"
#include "power.h"
#include "speakers.h"

namespace desktop::macmodel {
namespace {
// One processor at a time. Taken before the pin controllers' and the interrupt controller's.
Lock SoundLock;

bool within(uint64_t address, uint64_t base, uint64_t size) {
  return (address >= base) && (address < base + size);
}

/**********************************************************
 *   The port and its clock
 *
 *   Every register keeps what is written to it. What the samples that pass need of them is checked
 *   as they do.
 **********************************************************/

// Which of the four ports and clocks is the jack's.
constexpr uint64_t kPort = 2;
constexpr uint64_t kPorts = 0x39b600000;
constexpr uint64_t kPortSize = 0x4000;
constexpr uint64_t kAdapters = 0x39b500000;
constexpr uint64_t kAdapterSize = 0x8000;
constexpr uint64_t kClocks = 0x28e03c000;
constexpr uint64_t kClockSize = 0x4000;
constexpr uint64_t kOwnPort = kPorts + kPort * kPortSize;
constexpr uint64_t kOwnAdapter = kAdapters + kPort * kAdapterSize;
constexpr uint64_t kOwnClock = kClocks + kPort * kClockSize;
constinit Kept Registers;

uint32_t at(uint64_t address) { return Registers.at(address); }

// Whether the port sends its bit clock, which the codec runs on.
bool clocked() {
  return (at(kOwnClock) >> 31) && at(kOwnClock + 4) && (at(kOwnPort) & 1) &&
         (at(kOwnPort + 0x100) & 1) && ((at(kOwnPort + 0x600) & 6) == 6);
}

// Whether the unit of a direction moves samples, which has to be as the codec takes them: two slots
// of 32 bits, in this port's frames of 64.
bool moves(uint64_t unit, uint64_t shape, uint64_t slots, uint64_t adapter) {
  if ((at(kOwnPort + unit) & 3) != 1) {
    return false;
  }
  constexpr uint32_t kFollowsOwn = (kPort + 1) << 16;
  if (!clocked()) {
    fail("a sound port's unit on without its clocks, at", kOwnPort + unit);
  }
  if (((at(kOwnPort + unit + shape) & 0x70fff) != (kFollowsOwn | (0x10 << 4) | 1)) ||
      (at(kOwnPort + unit + slots) != ~0u) || (at(kOwnPort + unit + slots + 4) != ~3u) ||
      (at(kOwnPort + 0x108) != 31) || (at(kOwnPort + 0x10c) != 31) ||
      (at(kOwnAdapter + adapter) != ((2u << 20) | (2u << 13) | (2u << 5)))) {
    fail("a sound port set up as the codec is not, at", kOwnPort + unit);
  }
  return true;
}

bool plays();
bool records();

/**********************************************************
 *   The codec
 **********************************************************/

constexpr uint64_t kResetTime = 6000000;
constexpr uint32_t kPlugEvents = 0x0400;
constexpr uint32_t kClockState = 0x040e;
constexpr uint32_t kPlugState = 0x1288;
constexpr uint32_t kMicrophoneState = 0x147d;
constexpr uint32_t kPower = 0x1801;
constexpr uint32_t kPowerPlays = 1u << 4;
constexpr uint32_t kPowerRecords = 1u << 3;

struct Codec {
  Kept values;

  // When it was let out of reset.
  uint64_t since = 0;
};
constinit Codec Jack;
uint32_t JackEvents;

// The codec's registers, once it has started. A reset clears them.
Kept &codec() {
  auto since = resetReleasedSince(kJackResetPin);
  if (!since || (nanoseconds() - since < kResetTime)) {
    fail("the headphone jack's codec used before it has started, let go at", since);
  }
  if (since != Jack.since) {
    clear(&Jack, sizeof(Jack));
    Jack.since = since;
  }
  return Jack.values;
}

bool usesClock() { return (codec().at(0x0800) & 1) && (codec().at(0x0603) & 1); }

uint8_t readCodec(uint32_t number) {
  auto &values = codec();
  constexpr uint8_t kIdentity[] = {0x42, 0xa8, 0x4a};
  constexpr uint32_t kRevision = 0x73fe;
  constexpr uint32_t kSensing = 0x18;
  switch (number) {
  case 0x0000:
  case 0x0001:
  case 0x0002:
    return kIdentity[number];
  case kRevision:
    return 0x36;
  case kPlugEvents:
    return static_cast<uint8_t>(__atomic_exchange_n(&JackEvents, 0u, __ATOMIC_ACQ_REL));
  case kPlugState:
    return (values.at(0x1813) & 1) ? 0x0f : 0x0a; // the tip and the ring both touch, once watched
  case kMicrophoneState:
    return ((values.at(0x1474) & kSensing) == kSensing) ? 2 : 0;
  case kClockState:
    return (usesClock() && clocked()) ? (1 << 4) : 0;
  default:
    return static_cast<uint8_t>(values.at(number));
  }
}

void writeCodec(uint8_t, const uint8_t *bytes, uint32_t length) {
  if (length < 3) {
    return; // which register is read next
  }
  auto &values = codec();
  auto number = (uint32_t{bytes[0]} << 8) | bytes[1];
  if (length != 3) {
    fail("more than one of the codec's registers written at once, from", number);
  }
  if ((number == 0x1813) && (bytes[2] & 1) && !(values.at(number) & 1)) {
    __atomic_store_n(&JackEvents, 3u, __ATOMIC_RELEASE);
  }
  values.set(number, bytes[2]);
  if (usesClock() && !(values.at(kPower) & (kPowerPlays | kPowerRecords))) {
    fail("the codec's clock on with neither converter, by", number);
  }
}

void readCodec(uint8_t, const uint8_t *written, uint32_t count, uint8_t *into, uint32_t wanted) {
  if (count < 2) {
    fail("one of the codec's registers read without saying which,", count);
  }
  auto number = (uint32_t{written[0]} << 8) | written[1];
  for (uint32_t i = 0; i < wanted; ++i) {
    into[i] = readCodec(number + i);
  }
}

constexpr uint64_t kI2c = 0x39b048000;
constexpr uint64_t kI2cSize = 0x4000;
constinit I2c Bus(0x461, 96, 0x4b, 1, writeCodec, readCodec);

/**********************************************************
 *   The DMA controller
 **********************************************************/

constexpr uint64_t kDma = 0x39b400000;
constexpr uint64_t kDmaSize = 0x34000;
constexpr uint32_t kStream = 2;

// Both of its IOMMUs have to say the same of an address.
constexpr uint64_t kUnits[] = {0x39b004000, 0x39b008000};
constexpr uint64_t kUnitSize = 0x4000;
constinit Dart Units[] = {Dart(0x46a), Dart(0x46a)};

void reachFromPorts(uint64_t address, void *own, uint64_t size, bool write) {
  for (auto *to = static_cast<uint8_t *>(own); size;) {
    uint64_t physical = 0;
    uint64_t other = 0;
    if (!Units[0].translate(kStream, address, physical) ||
        !Units[1].translate(kStream, address, other) || (physical != other)) {
      fail("the sound ports' DMA controller sent to memory it does not reach, at", address);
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

// The headset's microphone hears a tone of 480 Hz.
void makeVoice(uint32_t *samples, uint32_t frames, uint64_t frame) {
  for (uint32_t i = 0; i < frames; ++i) {
    samples[i * 2] = ((frame + i) % 100 < 50) ? 0x01000000u : 0xff000000u;
    samples[i * 2 + 1] = 0;
  }
}

constinit Admac
    Dma(0x45e, 1, reachFromPorts, {.number = 8, .frameBytes = 8, .together = 1, .moves = plays},
        {.number = 11, .frameBytes = 8, .together = 1, .moves = records, .make = makeVoice},
        {.number = 0, .frameBytes = 24, .together = 2, .moves = speakersPlay, .take = playSpeakers},
        {.number = 3,
         .frameBytes = 24,
         .together = 2,
         .wordBytes = 2,
         .moves = speakersMeasure,
         .make = measureSpeakers});

bool plays() { return moves(0x300, 0x4, 0xc, 0x0000) && (at(kOwnPort + 0x608) == 0x10); }
bool records() { return moves(0x400, 0x8, 0x10, 0x4000) && (at(kOwnPort + 0x404) == 4); }

// Stops the run unless a register is the jack's port's, or what it is connected to the DMA
// controller or its clock with, or the speakers', whose amplifiers then have to be there.
void needOwn(uint64_t address) {
  if (within(address, kOwnPort, kPortSize) || within(address, kOwnAdapter, kAdapterSize) ||
      within(address, kOwnClock, kClockSize)) {
    return;
  }
  auto speakers = within(address, kPorts, 2 * kPortSize) ||
                  within(address, kAdapters, kAdapterSize) || within(address, kClocks, kClockSize);
  if (!speakers || !speakersWanted()) {
    fail("a sound port used that is not to be, at", address);
  }
}

bool isPortRegister(uint64_t address) {
  return within(address, kPorts, 4 * kPortSize) || within(address, kAdapters, 4 * kAdapterSize);
}
bool isClock(uint64_t address) { return within(address, kClocks, 5 * kClockSize); }

Dart *unitAt(uint64_t address) {
  for (uint32_t i = 0; i < 2; ++i) {
    if (within(address, kUnits[i], kUnitSize)) {
      return &Units[i];
    }
  }
  return nullptr;
}

// Where the register of a device that needs power is, or nothing if it is another's.
void needSoundPower(uint64_t address) {
  if (isPortRegister(address)) {
    auto port =
        (address >= kPorts) ? (address - kPorts) / kPortSize : (address - kAdapters) / kAdapterSize;
    needPower(kAudio, address);
    needPower(static_cast<DomainName>(kAudioPort0 + port), address);
  } else if (within(address, kDma, kDmaSize)) {
    needPower(kAudioDma, address);
  } else if (within(address, kI2c, kI2cSize)) {
    needPower(kI2c2, address);
  } else if (unitAt(address)) {
    needPower(kSioProcessor, address);
  }
}
} // namespace

bool isSound(uint64_t address) {
  return isPortRegister(address) || isClock(address) || within(address, kDma, kDmaSize) ||
         within(address, kI2c, kI2cSize) || unitAt(address) || isAlwaysOn(address) ||
         isAmplifierBus(address);
}

uint32_t soundRegister(uint64_t address) { return at(address); }

uint64_t readSound(uint64_t address, bool wide) {
  Region region(SoundLock);
  if (isAlwaysOn(address)) {
    return readAlwaysOn(address, wide);
  }
  if (wide) {
    fail("a register read or written in another size than its own, at", address);
  }
  if (isAmplifierBus(address)) {
    return readAmplifierBus(address);
  }
  needSoundPower(address);
  if (within(address, kI2c, kI2cSize)) {
    return Bus.read(address - kI2c);
  }
  if (within(address, kDma, kDmaSize)) {
    return Dma.read(address - kDma);
  }
  if (auto *unit = unitAt(address)) {
    return unit->read(address % kUnitSize);
  }
  needOwn(address);
  return at(address);
}

void writeSound(uint64_t address, uint64_t value, bool wide) {
  {
    Region region(SoundLock);
    if (isAlwaysOn(address)) {
      writeAlwaysOn(address, value, wide);
      return;
    }
    if (wide) {
      fail("a register read or written in another size than its own, at", address);
    }
    auto word = static_cast<uint32_t>(value);
    if (isAmplifierBus(address)) {
      writeAmplifierBus(address, word);
      return;
    }
    needSoundPower(address);
    if (within(address, kDma, kDmaSize)) {
      Dma.write(address - kDma, word);
      return;
    }
    if (auto *unit = unitAt(address)) {
      unit->write(address % kUnitSize, word);
      return;
    }
    if (!within(address, kI2c, kI2cSize)) {
      needOwn(address);
      Registers.set(address, word);
      return;
    }
    Bus.write(address - kI2c, word);
  }
  pinChanged();
}

uint64_t advanceSound() {
  Region region(SoundLock);
  auto now = nanoseconds();
  auto jack = Dma.advance(now);
  auto microphones = advanceMicrophones(now);
  return (!jack || (microphones && (microphones < jack))) ? microphones : jack;
}

// The clocks are no part of what is reset.
void resetSound() {
  Region region(SoundLock);
  uint32_t clocks[4][2];
  for (uint32_t i = 0; i < 4; ++i) {
    clocks[i][0] = at(kClocks + i * kClockSize);
    clocks[i][1] = at(kClocks + i * kClockSize + 4);
  }
  clear(&Registers, sizeof(Registers));
  for (uint32_t i = 0; i < 4; ++i) {
    Registers.set(kClocks + i * kClockSize, clocks[i][0]);
    Registers.set(kClocks + i * kClockSize + 4, clocks[i][1]);
  }
  Dma.reset();
}

bool jackInterrupts() { return __atomic_load_n(&JackEvents, __ATOMIC_ACQUIRE); }
} // namespace desktop::macmodel
