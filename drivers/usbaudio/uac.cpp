/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a USB audio device describes and streams
 *   Desktop Drivers
 **********************************************************/
#include "uac.h"

#include <algorithm>
#include <bitset>
#include <cstring>
#include <limits>

// Section numbers are those of the USB Device Class Definition for Audio Devices, release 1.0 or
// 2.0, and of its Data Formats.
namespace desktop::usb_audio {
namespace {
constexpr uint8_t kInterfaceDescriptor = 0x24;
constexpr uint8_t kEndpointDescriptor = 0x25;

// Control interface descriptors (1.0, A.5; 2.0, A.9).
constexpr uint8_t kHeader = 0x01;
constexpr uint8_t kInputTerminal = 0x02;
constexpr uint8_t kOutputTerminal = 0x03;
constexpr uint8_t kMixer = 0x04;
constexpr uint8_t kSelector = 0x05;
constexpr uint8_t kFeature = 0x06;
constexpr uint8_t kProcessing1 = 0x07;
constexpr uint8_t kExtension1 = 0x08;
constexpr uint8_t kEffect2 = 0x07;
constexpr uint8_t kProcessing2 = 0x08;
constexpr uint8_t kExtension2 = 0x09;
constexpr uint8_t kClockSource = 0x0a;
constexpr uint8_t kClockSelector = 0x0b;
constexpr uint8_t kClockMultiplier = 0x0c;
constexpr uint8_t kRateConverter = 0x0d;

// Streaming interface descriptors (1.0, A.6; 2.0, A.10), and the endpoint's.
constexpr uint8_t kGeneral = 0x01;
constexpr uint8_t kFormatType = 0x02;
constexpr uint8_t kFormatTypeI = 1;
constexpr uint16_t kPcm1 = 0x0001;
constexpr uint32_t kPcm2 = 1u << 0;
constexpr uint8_t kSamplingFrequency = 1u << 0;

// Endpoint attributes: isochronous, and which carries feedback.
constexpr uint8_t kTransferMask = 0x03;
constexpr uint8_t kIsochronous = 0x01;
constexpr uint8_t kUsageMask = 0x30;
constexpr uint8_t kUsageData = 0x00;
constexpr uint8_t kUsageFeedback = 0x10;
constexpr uint8_t kIn = 0x80;

uint16_t read16(const uint8_t *at) { return static_cast<uint16_t>(at[0] | (at[1] << 8)); }
uint32_t read24(const uint8_t *at) { return uint32_t{read16(at)} | (uint32_t{at[2]} << 16); }
uint32_t read32(const uint8_t *at) { return read24(at) | (uint32_t{at[3]} << 24); }

// Each descriptor in turn, whole. One that is cut short ends the walk.
template <typename Visit> void walk(std::span<const uint8_t> descriptors, Visit visit) {
  while (descriptors.size() >= 3) {
    size_t length = descriptors[0];
    if ((length < 3) || (length > descriptors.size())) {
      break;
    }
    visit(descriptors.first(length));
    descriptors = descriptors.subspan(length);
  }
}

// A count of pins at `at` and as many identifiers after it.
void readSources(std::span<const uint8_t> bytes, size_t at, Unit &unit) {
  if (bytes.size() <= at) {
    return;
  }
  auto count = std::min<size_t>(bytes[at], bytes.size() - at - 1);
  unit.sources.assign(bytes.begin() + static_cast<ptrdiff_t>(at + 1),
                      bytes.begin() + static_cast<ptrdiff_t>(at + 1 + count));
}

void readFeature1(std::span<const uint8_t> bytes, Unit &unit) {
  if (bytes.size() < 7) {
    return;
  }
  unit.sources = {bytes[4]};
  size_t size = bytes[5];
  for (size_t at = 6; size && (at + size < bytes.size()); at += size) {
    unit.controls.push_back({.mute = (bytes[at] & 1u) != 0, .volume = (bytes[at] & 2u) != 0});
  }
}

// Each control takes two bits, both set where it can be written.
void readFeature2(std::span<const uint8_t> bytes, Unit &unit) {
  if (bytes.size() < 6) {
    return;
  }
  unit.sources = {bytes[4]};
  for (size_t at = 5; at + 4 < bytes.size(); at += 4) {
    unit.controls.push_back({.mute = (bytes[at] & 0x3) == 0x3, .volume = (bytes[at] & 0xc) == 0xc});
  }
}

// The unit a descriptor describes, or nothing for the header and what is too short.
std::optional<Unit> readUnit(Version version, std::span<const uint8_t> bytes) {
  if (bytes.size() < 5) {
    return std::nullopt;
  }
  auto two = version == Version::kTwo;
  Unit unit{.id = bytes[3]};
  auto subtype = bytes[2];
  switch (subtype) {
  case kInputTerminal:
    if (bytes.size() < (two ? 8u : 6u)) {
      return std::nullopt;
    }
    unit.kind = Unit::Kind::kInput;
    unit.terminal = read16(&bytes[4]);
    unit.clock = two ? bytes[7] : 0;
    return unit;
  case kOutputTerminal:
    if (bytes.size() < (two ? 9u : 8u)) {
      return std::nullopt;
    }
    unit.kind = Unit::Kind::kOutput;
    unit.terminal = read16(&bytes[4]);
    unit.sources = {bytes[7]};
    unit.clock = two ? bytes[8] : 0;
    return unit;
  case kMixer:
    readSources(bytes, 4, unit);
    return unit;
  case kSelector:
    unit.kind = Unit::Kind::kSelector;
    readSources(bytes, 4, unit);
    return unit;
  case kFeature:
    unit.kind = Unit::Kind::kFeature;
    two ? readFeature2(bytes, unit) : readFeature1(bytes, unit);
    return unit;
  default:
    break;
  }
  if (!two) {
    if ((subtype == kProcessing1) || (subtype == kExtension1)) {
      readSources(bytes, 6, unit);
      return unit;
    }
    return std::nullopt;
  }
  switch (subtype) {
  case kEffect2:
    if (bytes.size() >= 7) {
      unit.sources = {bytes[6]};
    }
    return unit;
  case kProcessing2:
  case kExtension2:
    readSources(bytes, 6, unit);
    return unit;
  case kRateConverter:
    unit.sources = {bytes[4]};
    return unit;
  case kClockSource:
    unit.kind = Unit::Kind::kClock;
    unit.setsRate = (bytes.size() >= 6) && ((bytes[5] & 0x3) == 0x3);
    return unit;
  case kClockSelector:
    unit.kind = Unit::Kind::kClockSelector;
    readSources(bytes, 4, unit);
    return unit;
  // Passed through, as if it multiplied by one.
  case kClockMultiplier:
    unit.sources = {bytes[4]};
    return unit;
  default:
    return std::nullopt;
  }
}

// Walks from `at` against the way the sound flows, as far as `reached` says, noting the features
// and selections passed. Each unit is tried once, whatever a device says feeds what.
using Tried = std::bitset<256>;
template <typename Reached>
bool trace(const Topology &topology, uint8_t at, const Reached &reached, Path &path, Tried &tried) {
  const auto *unit = topology.find(at);
  if (!unit || tried.test(at)) {
    return false;
  }
  tried.set(at);
  if (unit->kind == Unit::Kind::kInput) {
    return reached(*unit);
  }
  for (size_t pin = 0; pin < unit->sources.size(); ++pin) {
    auto taken = path;
    if (unit->kind == Unit::Kind::kFeature) {
      taken.features.push_back(unit->id);
    } else if (unit->kind == Unit::Kind::kSelector) {
      taken.selections.emplace_back(unit->id, static_cast<uint8_t>(pin + 1));
    }
    if (trace(topology, unit->sources[pin], reached, taken, tried)) {
      path = std::move(taken);
      return true;
    }
  }
  return false;
}

bool microphone(uint16_t terminal) {
  return ((terminal >> 8) == 0x02) || ((terminal >> 8) == 0x04);
}
} // namespace

bool worn(uint16_t terminal) {
  return (terminal == 0x0302) || (terminal == 0x0303) || (terminal == 0x0401) ||
         (terminal == 0x0402);
}

const char *nameOf(uint16_t terminal, bool plays) {
  if (worn(terminal)) {
    return plays ? "headphones" : "headset microphone";
  }
  switch (terminal) {
  case 0x0602: // Digital audio interface.
  case 0x0605: // S/PDIF interface.
  case 0x0606:
  case 0x0607:
    return plays ? "digital output" : "digital input";
  case 0x0601: // Analog connector.
  case 0x0603: // Line connector.
  case 0x0604:
    return plays ? "line out" : "line in";
  default:
    return plays ? "speakers" : "microphone";
  }
}

const Unit *Topology::find(uint8_t id) const {
  auto found = std::ranges::find(units, id, &Unit::id);
  return (found == units.end()) ? nullptr : &*found;
}

std::optional<Path> Topology::playing(uint8_t id) const {
  for (const auto &unit : units) {
    if ((unit.kind != Unit::Kind::kOutput) || (unit.terminal == kTerminalUsb)) {
      continue;
    }
    Path path{.terminal = unit.terminal};
    Tried tried;
    if (trace(*this, unit.id, [id](const Unit &from) { return from.id == id; }, path, tried)) {
      return path;
    }
  }
  return std::nullopt;
}

std::optional<Path> Topology::recording(uint8_t id) const {
  for (auto wanted : {true, false}) {
    uint16_t terminal = 0;
    auto reached = [&](const Unit &from) {
      terminal = from.terminal;
      return (terminal != kTerminalUsb) && (microphone(terminal) == wanted);
    };
    Path path;
    Tried tried;
    if (trace(*this, id, reached, path, tried)) {
      path.terminal = terminal;
      return path;
    }
  }
  return std::nullopt;
}

bool parseTopology(std::span<const uint8_t> descriptors, Topology &out) {
  auto known = false;
  walk(descriptors, [&](std::span<const uint8_t> bytes) {
    if (bytes[1] != kInterfaceDescriptor) {
      return;
    }
    if (bytes[2] != kHeader) {
      if (auto unit = known ? readUnit(out.version, bytes) : std::nullopt) {
        out.units.push_back(std::move(*unit));
      }
      return;
    }
    if (known || (bytes.size() < 8)) {
      return;
    }
    auto release = read16(&bytes[3]);
    if ((release >> 8) == 0x01) {
      known = true;
      auto count = std::min<size_t>(bytes[7], bytes.size() - 8);
      out.streaming.assign(bytes.begin() + 8, bytes.begin() + 8 + static_cast<ptrdiff_t>(count));
    } else if ((release >> 8) == 0x02) {
      known = true;
      out.version = Version::kTwo;
    }
  });
  return known;
}

bool Format::takes(uint32_t rate) const {
  return rates.empty() ? (rate >= lowest) && (rate <= highest)
                       : std::ranges::find(rates, rate) != rates.end();
}

std::optional<Format> parseFormat(Version version, const Setting &setting) {
  Format format{.setting = setting.number};
  // Devices from before the usage bits leave them clear on the feedback endpoint too, which comes
  // after the data's.
  for (const auto &endpoint : setting.endpoints) {
    auto usage = endpoint.attributes & kUsageMask;
    if ((endpoint.attributes & kTransferMask) != kIsochronous) {
      continue;
    }
    if (!format.data.address && (usage != kUsageFeedback)) {
      format.data = endpoint;
    } else if (!format.feedback.address && ((usage == kUsageFeedback) || (usage == kUsageData))) {
      format.feedback = endpoint;
    }
  }
  if (!format.data.address || !format.data.bytes) {
    return std::nullopt;
  }
  format.plays = !(format.data.address & kIn);
  // Feedback comes the other way.
  if (format.feedback.address && (!format.plays || !(format.feedback.address & kIn))) {
    format.feedback = {};
  }

  auto two = version == Version::kTwo;
  auto linear = false, typeI = false;
  walk(setting.descriptors, [&](std::span<const uint8_t> bytes) {
    if ((bytes[1] == kEndpointDescriptor) && (bytes[2] == kGeneral) && (bytes.size() >= 4)) {
      format.setsRate = !two && (bytes[3] & kSamplingFrequency);
      return;
    }
    if (bytes[1] != kInterfaceDescriptor) {
      return;
    }
    if (bytes[2] == kGeneral) {
      if (two && (bytes.size() >= 11)) {
        format.terminal = bytes[3];
        linear = (bytes[5] == kFormatTypeI) && (read32(&bytes[6]) & kPcm2);
        format.channels = bytes[10];
      } else if (!two && (bytes.size() >= 7)) {
        format.terminal = bytes[3];
        linear = read16(&bytes[5]) == kPcm1;
      }
    } else if ((bytes[2] == kFormatType) && (bytes.size() >= 6) && (bytes[3] == kFormatTypeI)) {
      if (two) {
        typeI = true;
        format.sampleBytes = bytes[4];
        format.highest = std::numeric_limits<uint32_t>::max();
      } else if (bytes.size() >= 8) {
        typeI = true;
        format.channels = bytes[4];
        format.sampleBytes = bytes[5];
        size_t count = bytes[7];
        if (!count && (bytes.size() >= 14)) {
          format.lowest = read24(&bytes[8]);
          format.highest = read24(&bytes[11]);
        }
        for (size_t at = 8; count && (at + 3 <= bytes.size()); at += 3, --count) {
          format.rates.push_back(read24(&bytes[at]));
        }
      }
    }
  });
  auto known = linear && typeI && format.channels && (format.sampleBytes >= 2) &&
               (format.sampleBytes <= 4) && (!format.rates.empty() || format.highest);
  return known ? std::optional(std::move(format)) : std::nullopt;
}

uint32_t intervalsPerSecond(bool fullSpeed, uint8_t interval) {
  return (fullSpeed ? 1000u : 8000u) >> (std::clamp<unsigned>(interval, 1, 4) - 1);
}

std::vector<Format> choose(std::span<const Format> formats, uint32_t rate, bool fullSpeed) {
  std::vector<Format> chosen;
  for (const auto &format : formats) {
    auto intervals = intervalsPerSecond(fullSpeed, format.data.interval);
    auto frames = (rate + intervals - 1) / intervals;
    if (format.takes(rate) && (frames * format.frameBytes() <= format.data.bytes)) {
      chosen.push_back(format);
    }
  }
  auto order = [](const Format &format) {
    auto channels = (format.channels == 1) ? 0x100u : format.channels;
    return std::pair(channels, format.sampleBytes);
  };
  std::ranges::stable_sort(chosen, {}, order);
  return chosen;
}

bool rangeHolds(std::span<const uint8_t> range, uint32_t rate) {
  if (range.size() < 2) {
    return false;
  }
  auto count = std::min<size_t>(read16(range.data()), (range.size() - 2) / 12);
  for (size_t index = 0; index < count; ++index) {
    const auto *each = range.data() + 2 + 12 * index;
    auto minimum = read32(each), maximum = read32(each + 4), step = read32(each + 8);
    if ((rate >= minimum) && (rate <= maximum) && (!step || !((rate - minimum) % step))) {
      return true;
    }
  }
  return false;
}

int16_t unity(const VolumeRange &range) {
  if (range.minimum >= 0) {
    return range.minimum;
  }
  auto highest = std::min<int>(range.maximum, 0);
  if (range.step > 0) {
    highest = range.minimum + (highest - range.minimum) / range.step * range.step;
  }
  return static_cast<int16_t>(highest);
}

void encode(const Format &format, std::span<const int16_t> frames, uint8_t *into) {
  auto count = frames.size() / 2;
  auto place = format.sampleBytes;
  memset(into, 0, count * format.frameBytes());
  auto put = [place](uint8_t *at, int value) {
    at[place - 2] = static_cast<uint8_t>(value);
    at[place - 1] = static_cast<uint8_t>(value >> 8);
  };
  for (size_t frame = 0; frame < count; ++frame, into += format.frameBytes()) {
    int left = frames[2 * frame], right = frames[2 * frame + 1];
    if (format.channels == 1) {
      put(into, (left + right) / 2);
      continue;
    }
    put(into, left);
    put(into + place, right);
  }
}

void decode(const Format &format, const uint8_t *from, std::span<int16_t> frames) {
  auto place = format.sampleBytes;
  for (size_t frame = 0; frame < frames.size() / 2; ++frame, from += format.frameBytes()) {
    frames[2 * frame] = static_cast<int16_t>(read16(from + place - 2));
    frames[2 * frame + 1] = (format.channels == 1)
                                ? frames[2 * frame]
                                : static_cast<int16_t>(read16(from + 2 * place - 2));
  }
}

Pacer::Pacer(uint32_t rate, bool fullSpeed, uint8_t interval, uint32_t mostFrames)
    : shift_(std::clamp<unsigned>(interval, 1, 4) - 1),
      intervals_(intervalsPerSecond(fullSpeed, interval)), most_(mostFrames) {
  nominal_ = now_ = (uint64_t{rate} << 32) / intervals_;
}

uint32_t Pacer::next() {
  phase_ += now_;
  auto frames = static_cast<uint32_t>(phase_ >> 32);
  phase_ &= 0xffffffff;
  return std::min(frames, most_);
}

uint32_t Pacer::most(uint32_t packets) const {
  return static_cast<uint32_t>((now_ * packets + phase_) >> 32);
}

bool Pacer::follow(std::span<const uint8_t> feedback) {
  if (feedback.size() < 3) {
    return false;
  }
  auto raw = (feedback.size() == 3) ? uint64_t{read24(feedback.data())} << 2
                                    : uint64_t{read32(feedback.data())};
  if (!raw) {
    return false;
  }
  // The power of two that brings it nearest the nominal rate, which is 1 for a device that keeps to
  // the specification.
  auto value = (raw << 16) << shift_;
  while (value * 3 < nominal_ * 2) {
    value *= 2;
  }
  while (value * 3 > nominal_ * 4) {
    value /= 2;
  }
  auto away = (value > nominal_) ? value - nominal_ : nominal_ - value;
  if (away > nominal_ / 8) {
    return false;
  }
  now_ = value;
  return true;
}

uint64_t Pacer::millihertz() const {
  return static_cast<uint64_t>((static_cast<unsigned __int128>(now_) * intervals_ * 1000) >> 32);
}
} // namespace desktop::usb_audio
