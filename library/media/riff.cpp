/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Codecs as Windows' video and sound headers name them
 *   Desktop Libraries
 **********************************************************/
#include "riff.h"
#include "bytes.h"
#include <algorithm>
#include <cstdlib>
#include <string_view>

namespace desktop::media {
namespace {

// Little-endian, as Windows' headers are, from `at` in `bytes`, which holds them.
uint16_t le16(std::span<const uint8_t> bytes, size_t at) {
  return static_cast<uint16_t>(bytes[at] | bytes[at + 1] << 8);
}

uint32_t le32(std::span<const uint8_t> bytes, size_t at) {
  return static_cast<uint32_t>(bytes[at]) | static_cast<uint32_t>(bytes[at + 1]) << 8 |
         static_cast<uint32_t>(bytes[at + 2]) << 16 | static_cast<uint32_t>(bytes[at + 3]) << 24;
}

// `fourcc` with its letters made capitals, since files spell many both ways.
uint32_t capitals(uint32_t fourcc) {
  uint32_t made = 0;
  for (int shift = 24; shift >= 0; shift -= 8) {
    auto letter = static_cast<uint8_t>(fourcc >> shift);
    if (letter >= 'a' && letter <= 'z') {
      letter = static_cast<uint8_t>(letter - 'a' + 'A');
    }
    made |= static_cast<uint32_t>(letter) << shift;
  }
  return made;
}

struct Named {
  std::string_view fourcc;
  Codec codec;
};

// Each in capitals.
constexpr Named kFourccs[] = {
    {"XVID", Codec::kMpeg4Part2}, {"DIVX", Codec::kMpeg4Part2},
    {"DX50", Codec::kMpeg4Part2}, {"FMP4", Codec::kMpeg4Part2},
    {"MP4V", Codec::kMpeg4Part2}, {"MP4S", Codec::kMpeg4Part2},
    {"M4S2", Codec::kMpeg4Part2}, {"3IV2", Codec::kMpeg4Part2},
    {"DIV3", Codec::kMsMpeg4v3},  {"DIV4", Codec::kMsMpeg4v3},
    {"DIV5", Codec::kMsMpeg4v3},  {"DIV6", Codec::kMsMpeg4v3},
    {"MP43", Codec::kMsMpeg4v3},  {"AP41", Codec::kMsMpeg4v3},
    {"COL1", Codec::kMsMpeg4v3},  {"MP42", Codec::kMsMpeg4v2},
    {"DIV2", Codec::kMsMpeg4v2},  {"MPG4", Codec::kMsMpeg4v1},
    {"MP41", Codec::kMsMpeg4v1},  {"DIV1", Codec::kMsMpeg4v1},
    {"H264", Codec::kH264},       {"X264", Codec::kH264},
    {"AVC1", Codec::kH264},       {"DAVC", Codec::kH264},
    {"HEVC", Codec::kHevc},       {"H265", Codec::kHevc},
    {"HVC1", Codec::kHevc},       {"H263", Codec::kH263},
    {"U263", Codec::kH263},       {"S263", Codec::kH263},
    {"X263", Codec::kH263},       {"FLV1", Codec::kSorensonSpark},
    {"VP60", Codec::kVp6},        {"VP61", Codec::kVp6},
    {"VP62", Codec::kVp6},        {"VP6F", Codec::kVp6},
    {"VP80", Codec::kVp8},        {"VP90", Codec::kVp9},
    {"AV01", Codec::kAv1},        {"WMV1", Codec::kWmv1},
    {"WMV2", Codec::kWmv2},       {"WMV3", Codec::kWmv3},
    {"WVC1", Codec::kVc1},        {"WMVA", Codec::kVc1},
    {"MJPG", Codec::kMjpeg},      {"AVRN", Codec::kMjpeg},
    {"LJPG", Codec::kMjpeg},      {"JPGL", Codec::kMjpeg},
    {"AVDJ", Codec::kMjpeg},      {"IJPG", Codec::kMjpeg},
    {"DVSD", Codec::kDv},         {"DV25", Codec::kDv},
    {"DV50", Codec::kDv},         {"DVHD", Codec::kDv},
    {"DVSL", Codec::kDv},         {"CDVC", Codec::kDv},
    {"MPG1", Codec::kMpeg1Video}, {"PIM1", Codec::kMpeg1Video},
    {"MPG2", Codec::kMpeg2Video}, {"PIM2", Codec::kMpeg2Video},
    {"MPEG", Codec::kMpeg2Video}, {"MX5P", Codec::kMpeg2Video},
    {"APCH", Codec::kProRes},     {"APCN", Codec::kProRes},
    {"APCS", Codec::kProRes},     {"APCO", Codec::kProRes},
    {"AP4H", Codec::kProRes},     {"AP4X", Codec::kProRes},
    {"AVDN", Codec::kDnxhd},      {"AVDH", Codec::kDnxhd},
    {"I420", Codec::kRawVideo},   {"IYUV", Codec::kRawVideo},
    {"YV12", Codec::kRawVideo},   {"YUY2", Codec::kRawVideo},
    {"UYVY", Codec::kRawVideo},   {"Y800", Codec::kRawVideo},
};

// BI_RGB: pixels as they are, of the header's bits.
constexpr uint32_t kRgb = 0;
} // namespace

Codec codecOfFourcc(uint32_t code) {
  if (code == kRgb) {
    return Codec::kRawVideo;
  }
  auto made = capitals(code);
  for (const auto &each : kFourccs) {
    if (fourcc(each.fourcc) == made) {
      return each.codec;
    }
  }
  return Codec::kUnknown;
}

Codec codecOfWaveTag(uint16_t tag) {
  switch (tag) {
  case 0x0001:
  case 0x0003:
    return Codec::kPcm;
  case 0x0002:
    return Codec::kAdpcmMs;
  case 0x0011:
    return Codec::kAdpcmIma;
  case 0x0050:
    return Codec::kMp2;
  case 0x0055:
    return Codec::kMp3;
  case 0x00ff:
    return Codec::kAac;
  case 0x0160:
    return Codec::kWma1;
  case 0x0161:
    return Codec::kWma2;
  case 0x0162:
    return Codec::kWmaPro;
  case 0x0163:
    return Codec::kWmaLossless;
  case 0x2000:
    return Codec::kAc3;
  case 0x2001:
    return Codec::kDts;
  default:
    return Codec::kUnknown;
  }
}

bool fromBitmapInfo(std::span<const uint8_t> header, Track &track) {
  constexpr size_t kSize = 40;
  if (header.size() < kSize) {
    return false;
  }
  auto size = std::max<size_t>(le32(header, 0), kSize);
  auto width = static_cast<int32_t>(le32(header, 4));
  // Negative for rows from the top down.
  auto height = static_cast<int32_t>(le32(header, 8));
  auto bits = le16(header, 14);
  auto compression = le32(header, 16);
  // A FourCC's first letter is its lowest byte here.
  auto code = __builtin_bswap32(compression);
  track.video = true;
  track.codec = codecOfFourcc(code);
  track.tag = code;
  track.width = static_cast<uint32_t>(std::abs(width));
  track.height = static_cast<uint32_t>(std::abs(height));
  track.bits = bits;
  if (header.size() > size) {
    track.config.assign(header.begin() + static_cast<ptrdiff_t>(size), header.end());
  }
  return true;
}

bool fromWaveFormat(std::span<const uint8_t> header, Track &track) {
  // WAVEFORMAT, which PCM's may end after, then cbSize and what it counts.
  constexpr size_t kSize = 16;
  if (header.size() < kSize) {
    return false;
  }
  uint16_t tag = le16(header, 0);
  track.channels = le16(header, 2);
  track.rate = le32(header, 4);
  track.bitRate = le32(header, 8) * 8;
  track.blockAlign = le16(header, 12);
  track.bits = le16(header, 14);
  size_t extra = 0;
  size_t after = kSize;
  if (header.size() >= kSize + 2) {
    extra = std::min<size_t>(le16(header, kSize), header.size() - kSize - 2);
    after = kSize + 2;
  }
  // WAVEFORMATEXTENSIBLE: the valid bits, which channels, and a GUID whose first two bytes are the
  // format tag.
  constexpr uint16_t kExtensible = 0xfffe;
  constexpr size_t kExtension = 22;
  if (tag == kExtensible && extra >= kExtension) {
    tag = le16(header, after + 6);
    after += kExtension;
    extra -= kExtension;
  }
  track.video = false;
  track.codec = codecOfWaveTag(tag);
  track.tag = tag;
  track.floating = tag == 0x0003;
  track.config.assign(header.begin() + static_cast<ptrdiff_t>(after),
                      header.begin() + static_cast<ptrdiff_t>(after + extra));
  return true;
}
} // namespace desktop::media
