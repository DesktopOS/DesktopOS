/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a USB camera describes and negotiates
 *   Desktop Drivers
 **********************************************************/
#include "uvc.h"

#include <algorithm>
#include <cstring>
#include <optional>

namespace desktop::usb_video {
namespace {
constexpr uint8_t kClassInterface = 0x24;

// A control interface's descriptors (UVC 1.5, A.5) and a streaming interface's (A.6).
constexpr uint8_t kControlHeader = 0x01;
constexpr uint8_t kInputHeader = 0x01;
constexpr uint8_t kFormatUncompressed = 0x04;
constexpr uint8_t kFrameUncompressed = 0x05;
constexpr uint8_t kFormatMjpeg = 0x06;
constexpr uint8_t kFrameMjpeg = 0x07;
constexpr uint8_t kColorMatching = 0x0d;

// Any other format's descriptor ends the one before it: these are the rest of A.6's.
constexpr uint8_t kFormatMpeg2ts = 0x0a;
constexpr uint8_t kFormatDv = 0x0c;
constexpr uint8_t kFormatFrameBased = 0x10;
constexpr uint8_t kFormatStreamBased = 0x12;
constexpr uint8_t kFormatH264 = 0x13;
constexpr uint8_t kFormatH264Simulcast = 0x15;
constexpr uint8_t kFormatVp8 = 0x16;
constexpr uint8_t kFormatVp8Simulcast = 0x17;

// bMatrixCoefficients' value for BT.709 (UVC 1.5, table 3-13).
constexpr uint8_t kMatrixBt709 = 1;

// The intervals listed for a camera that gives a range of them rather than a list, in 100 ns units.
constexpr uint32_t kCommonIntervals[] = {166666, 200000, 333333,  400000,
                                         500000, 666666, 1000000, 2000000};

// Formats are named by GUIDs, most of which are a four-character code and this.
constexpr uint8_t kFourCcSuffix[12] = {0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
                                       0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71};

struct KnownGuid {
  uint8_t code[4];
  Encoding encoding;
  bool infrared;
};

// Direct3D's number for 8-bit luma, 50, stands where the code would: Windows' name for what an
// infrared sensor sends.
constexpr KnownGuid kKnownGuids[] = {
    {{'Y', 'U', 'Y', '2'}, Encoding::kYuyv, false}, {{'N', 'V', '1', '2'}, Encoding::kNv12, false},
    {{'Y', '8', '0', '0'}, Encoding::kGray, false}, {{'Y', '8', ' ', ' '}, Encoding::kGray, false},
    {{'G', 'R', 'E', 'Y'}, Encoding::kGray, false}, {{50, 0, 0, 0}, Encoding::kGray, true},
};

uint16_t read16(const uint8_t *at) { return static_cast<uint16_t>(at[0] | (at[1] << 8)); }

uint32_t read32(const uint8_t *at) { return read16(at) | (uint32_t{read16(at + 2)} << 16); }

void write32(uint8_t *at, uint32_t value) {
  for (int byte = 0; byte < 4; ++byte) {
    at[byte] = static_cast<uint8_t>(value >> (8 * byte));
  }
}

// Infrared's codes come with a suffix of their own in some cameras (0x0002 where the rest have
// 0x0000), so only the last eight bytes are compared.
const KnownGuid *knownGuid(const uint8_t *guid) {
  for (const auto &known : kKnownGuids) {
    if (!memcmp(guid, known.code, sizeof(known.code)) && !memcmp(guid + 8, kFourCcSuffix + 4, 8)) {
      return &known;
    }
  }
  return nullptr;
}

// Calls `visit` with each class-specific descriptor whole, until one is malformed.
template <typename Visitor> void walk(std::span<const uint8_t> descriptors, Visitor &&visit) {
  for (size_t at = 0; at + 3 <= descriptors.size();) {
    size_t length = descriptors[at];
    if ((length < 3) || (length > descriptors.size() - at)) {
      return;
    }
    if (descriptors[at + 1] == kClassInterface) {
      visit(descriptors[at + 2], descriptors.subspan(at, length));
    }
    at += length;
  }
}

std::vector<uint32_t> readIntervals(std::span<const uint8_t> frame) {
  std::vector<uint32_t> intervals;
  size_t count = frame[25];
  if (count) {
    for (size_t index = 0; (index < count) && (26 + index * 4 + 4 <= frame.size()); ++index) {
      intervals.push_back(read32(frame.data() + 26 + index * 4));
    }
  } else if (frame.size() >= 38) {
    auto shortest = read32(frame.data() + 26);
    auto longest = read32(frame.data() + 30);
    intervals.push_back(shortest);
    intervals.push_back(longest);
    for (auto common : kCommonIntervals) {
      if ((common > shortest) && (common < longest)) {
        intervals.push_back(common);
      }
    }
  }
  std::erase(intervals, 0u);
  std::sort(intervals.begin(), intervals.end());
  intervals.erase(std::unique(intervals.begin(), intervals.end()), intervals.end());
  return intervals;
}
} // namespace

size_t Format::exactSize() const {
  auto pixels = size_t{width} * height;
  switch (encoding) {
  case Encoding::kYuyv:
    return pixels * 2;
  case Encoding::kNv12:
    return size_t{width} * (height + (height + 1u) / 2);
  case Encoding::kGray:
    return pixels;
  case Encoding::kMjpeg:
    break;
  }
  return 0;
}

size_t Format::capacity() const {
  // A JPEG picture larger than the samples it holds is no use to anyone, and some cameras'
  // descriptors say less than they send.
  auto exact = exactSize();
  return exact ? exact : std::max<size_t>(size_t{width} * height * 2, 64 * 1024);
}

uint32_t Format::nearest(uint32_t microseconds) const {
  auto wanted = uint64_t{microseconds} * 10;
  auto distance = [&](uint32_t interval) {
    return interval > wanted ? interval - wanted : wanted - interval;
  };
  return *std::min_element(intervals.begin(), intervals.end(), [&](uint32_t one, uint32_t other) {
    return distance(one) < distance(other);
  });
}

bool parseStreaming(std::span<const uint8_t> descriptors, StreamingInterface &out) {
  out = {};
  auto header = false;

  // The format whose frames are being read, and where its first is in `out`.
  std::optional<Format> current;
  uint8_t frameType = 0;
  size_t first = 0;

  walk(descriptors, [&](uint8_t subtype, std::span<const uint8_t> bytes) {
    switch (subtype) {
    case kInputHeader:
      if (bytes.size() >= 7) {
        header = true;
        out.endpoint = bytes[6];
      }
      break;

    case kFormatUncompressed:
    case kFormatMjpeg: {
      current.reset();
      first = out.formats.size();
      if (subtype == kFormatMjpeg) {
        if (bytes.size() >= 4) {
          current.emplace().formatIndex = bytes[3];
          frameType = kFrameMjpeg;
        }
        break;
      }
      auto known = (bytes.size() >= 22) ? knownGuid(bytes.data() + 5) : nullptr;
      if (known) {
        auto &format = current.emplace();
        format.encoding = known->encoding;
        format.infrared = known->infrared;
        format.formatIndex = bytes[3];
        frameType = kFrameUncompressed;
      }
      break;
    }

    case kFrameUncompressed:
    case kFrameMjpeg: {
      if (!current || (subtype != frameType) || (bytes.size() < 26)) {
        break;
      }
      auto format = *current;
      format.frameIndex = bytes[3];
      format.width = read16(bytes.data() + 5);
      format.height = read16(bytes.data() + 7);
      format.largest = read32(bytes.data() + 17);
      format.intervals = readIntervals(bytes);

      // Four-to-two chroma is shared by two samples across.
      if (format.width && format.height && !(format.width & 1) && !format.intervals.empty()) {
        out.formats.push_back(std::move(format));
      }
      break;
    }

    case kColorMatching:
      if (current && (bytes.size() >= 6)) {
        for (auto index = first; index < out.formats.size(); ++index) {
          out.formats[index].bt709 = bytes[5] == kMatrixBt709;
        }
      }
      break;

    case kFormatMpeg2ts:
    case kFormatDv:
    case kFormatFrameBased:
    case kFormatStreamBased:
    case kFormatH264:
    case kFormatH264Simulcast:
    case kFormatVp8:
    case kFormatVp8Simulcast:
      current.reset();
      break;

    default:
      break;
    }
  });
  return header;
}

bool parseControl(std::span<const uint8_t> descriptors, ControlInterface &out) {
  out = {};
  auto header = false;
  walk(descriptors, [&](uint8_t subtype, std::span<const uint8_t> bytes) {
    if (header || (subtype != kControlHeader) || (bytes.size() < 12)) {
      return;
    }
    header = true;
    out.version = read16(bytes.data() + 3);
    for (size_t index = 0; (index < bytes[11]) && (12 + index < bytes.size()); ++index) {
      out.streaming.push_back(bytes[12 + index]);
    }
  });
  return header;
}

size_t probeLength(uint16_t version) {
  return (version < 0x0110) ? 26 : (version < 0x0150) ? 34 : 48;
}

void writeProbe(std::span<uint8_t> bytes, const Probe &probe) {
  // bmHint: the interval is what matters, and the camera adjusts the rest to it.
  bytes[0] = 1;
  bytes[1] = 0;
  bytes[2] = probe.formatIndex;
  bytes[3] = probe.frameIndex;
  write32(bytes.data() + 4, probe.interval);
}

bool readProbe(std::span<const uint8_t> bytes, Probe &out) {
  if (bytes.size() < 26) {
    return false;
  }
  out.formatIndex = bytes[2];
  out.frameIndex = bytes[3];
  out.interval = read32(bytes.data() + 4);
  out.largestFrame = read32(bytes.data() + 18);
  out.largestPayload = read32(bytes.data() + 22);
  return true;
}

std::vector<Setting> chooseSettings(std::vector<Setting> settings, uint32_t payload) {
  std::erase_if(settings, [](const Setting &setting) { return !setting.bytes; });
  std::stable_sort(settings.begin(), settings.end(), [](const Setting &one, const Setting &other) {
    return one.bytes < other.bytes;
  });
  auto enough = std::find_if(settings.begin(), settings.end(),
                             [&](const Setting &setting) { return setting.bytes >= payload; });
  std::vector<Setting> ordered(enough, settings.end());
  if (enough != settings.begin()) {
    ordered.push_back(*(enough - 1));
  }
  return ordered;
}

uint32_t bulkTransferSize(uint32_t payload, uint32_t packet, uint32_t limit) {
  packet = std::max(packet, 1u);
  auto packets = std::max<uint64_t>(1, (uint64_t{payload} + packet - 1) / packet);
  auto most = std::max(1u, limit / packet);
  if ((packets <= most) || (payload % packet)) {
    return static_cast<uint32_t>(std::min<uint64_t>(packets, most)) * packet;
  }
  for (auto each = most; each > 1; --each) {
    if (!(packets % each)) {
      return each * packet;
    }
  }
  return packet;
}
} // namespace desktop::usb_video
