/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Mac's display coprocessor says of its display
 *   Desktop Drivers
 **********************************************************/
#include "attributes.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

namespace desktop::apple_dcp {
namespace {
constexpr uint32_t kStart = 0xd3;

// What a value is, in the five bits above its 24 of length: a count for one that holds others,
// bytes for text, and the value itself for a flag.
constexpr unsigned kKindShift = 24;
constexpr uint32_t kKindMask = 0x1f;
constexpr uint32_t kLengthMask = (1u << kKindShift) - 1;
constexpr uint32_t kNever = 3u << 29;
enum : uint32_t {
  kNamed = 1,
  kListed = 2,
  kNumber = 4,
  kText = 9,
  kBytes = 10,
  kFlag = 11,
};

// More levels than anything has.
constexpr unsigned kDeepest = 16;

class Reader {
public:
  explicit Reader(std::span<const uint8_t> bytes) : bytes_(bytes) {}

  template <typename Number> bool take(Number &number) {
    if (bytes_.size() - at_ < sizeof(number)) {
      return false;
    }
    std::memcpy(&number, bytes_.data() + at_, sizeof(number));
    at_ += sizeof(number);
    return true;
  }

  bool value(Attribute &into, unsigned depth = 0) {
    at_ = std::min((at_ + 3) & ~size_t{3}, bytes_.size());
    uint32_t head = 0;
    if ((depth == kDeepest) || !take(head) || (head & kNever)) {
      return false;
    }
    auto length = head & kLengthMask;
    switch ((head >> kKindShift) & kKindMask) {
    case kNamed:
      for (uint32_t i = 0; i < length; ++i) {
        Attribute name;
        Attribute held;
        if (!value(name, depth + 1) || !value(held, depth + 1)) {
          return false;
        }
        into.named.push_back({std::move(name.text), std::move(held)});
      }
      return true;
    case kListed:
      for (uint32_t i = 0; i < length; ++i) {
        if (!value(into.listed.emplace_back(), depth + 1)) {
          return false;
        }
      }
      return true;
    case kNumber:
      return take(into.number);
    case kText:
    case kBytes:
      if (length > bytes_.size() - at_) {
        return false;
      }
      into.text.assign(reinterpret_cast<const char *>(bytes_.data() + at_), length);
      at_ += length;
      return true;
    case kFlag:
      into.number = length != 0;
      return true;
    default:
      return false;
    }
  }

private:
  std::span<const uint8_t> bytes_;
  size_t at_ = 0;
};

// How a mode's colors are sent.
constexpr int64_t kOrdinaryCurve = 0;
constexpr int64_t kRgb = 0;
constexpr int64_t kDeepestColor = 10;

// The best of a mode's ways to send colors: as RGB and for an ordinary picture if it can be.
std::optional<uint32_t> bestColor(const Attribute &colors) {
  std::optional<uint32_t> best;
  auto bestRank = std::pair<int, int64_t>{-1, -1};
  for (const auto &color : colors.listed) {
    auto score = color.numberOf("Score", -1);
    auto identifier = color.numberOf("ID", -1);
    if (color.numberOf("IsVirtual", 1) || (score < 0) || (identifier < 0)) {
      continue;
    }
    auto ordinary = color.numberOf("EOTF", -1) == kOrdinaryCurve;
    auto rgb = (color.numberOf("PixelEncoding", -1) == kRgb) &&
               (color.numberOf("Depth", std::numeric_limits<int64_t>::max()) <= kDeepestColor);
    auto rank = std::pair{ordinary ? (rgb ? 2 : 1) : 0, score};
    if (rank > bestRank) {
      bestRank = rank;
      best = static_cast<uint32_t>(identifier);
    }
  }
  return best;
}
} // namespace

const Attribute *Attribute::find(const char *name) const {
  auto found =
      std::find_if(named.begin(), named.end(), [&](const auto &each) { return each.name == name; });
  return (found != named.end()) ? &found->value : nullptr;
}

int64_t Attribute::numberOf(const char *name, int64_t otherwise) const {
  auto found = find(name);
  return found ? found->number : otherwise;
}

std::optional<Attribute> parseAttributes(std::span<const uint8_t> bytes) {
  Reader reader(bytes);
  uint32_t start = 0;
  Attribute whole;
  if (!reader.take(start) || (start != kStart) || !reader.value(whole)) {
    return std::nullopt;
  }
  return whole;
}

std::vector<Mode> parseModes(const Attribute &timings) {
  std::vector<Mode> modes;
  const Mode *preferred = nullptr;
  Mode first;
  for (const auto &timing : timings.listed) {
    auto across = timing.find("HorizontalAttributes");
    auto down = timing.find("VerticalAttributes");
    auto colors = timing.find("ColorModes");
    auto identifier = timing.numberOf("ID", -1);
    if (!across || !down || !colors || (identifier < 0) || timing.numberOf("IsVirtual", 0)) {
      continue;
    }
    auto color = bestColor(*colors);
    auto width = across->numberOf("Active", 0);
    auto height = down->numberOf("Active", 0);
    // In units of 1/65536 Hz.
    auto rate = down->numberOf("PreciseSyncRate", 0);
    constexpr int64_t kMost = 1 << 16;
    if (!color || (width <= 0) || (width >= kMost) || (height <= 0) || (height >= kMost) ||
        (rate <= 0) || (rate >= (kMost << 16))) {
      continue;
    }
    Mode mode{.width = static_cast<uint32_t>(width),
              .height = static_cast<uint32_t>(height),
              .refreshMillihertz = static_cast<uint32_t>((rate * 1000 + (1 << 15)) >> 16),
              .timing = static_cast<uint32_t>(identifier),
              .color = *color,
              .score = timing.numberOf("Score", 0)};
    auto wanted = timing.numberOf("IsPreferred", 0) != 0;
    if (!preferred || wanted) {
      first = mode;
      preferred = &first;
    }
    modes.push_back(mode);
  }

  std::stable_sort(modes.begin(), modes.end(), [&](const Mode &a, const Mode &b) {
    auto own = [&](const Mode &mode) {
      return (mode.width == first.width) && (mode.height == first.height);
    };
    if (own(a) != own(b)) {
      return own(a);
    }
    return std::pair{a.refreshMillihertz, a.score} > std::pair{b.refreshMillihertz, b.score};
  });
  return modes;
}
} // namespace desktop::apple_dcp
