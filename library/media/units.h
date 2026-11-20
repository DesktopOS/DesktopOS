/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   H.264's and HEVC's units as containers keep them
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include "bytes.h"
#include <cstdint>
#include <vector>

// MP4 and Matroska keep H.264 and HEVC streams as units each after its length, with the parameter
// sets in the track's decoder configuration record; decoders read them as units each after a start
// code, the parameter sets in the stream. Header-only, since each decoder's file is compiled
// against its own library's headers (decoders.h).
namespace desktop::media {

// An AVC decoder configuration record's sequence and picture parameter sets, as start-coded units,
// and how long the samples' length prefixes are.
inline bool avcParameters(const std::vector<uint8_t> &config, std::vector<uint8_t> &header,
                          int &lengthSize) {
  Bytes record(config);
  if (record.u8() != 1) {
    return false;
  }
  record.skip(3);
  lengthSize = (record.u8() & 0x3) + 1;
  for (int kind = 0; kind < 2; ++kind) {
    auto count = kind == 0 ? record.u8() & 0x1f : record.u8();
    for (int index = 0; index < count; ++index) {
      auto size = record.u16();
      auto unit = record.bytes(size);
      if (record.failed()) {
        return false;
      }
      header.insert(header.end(), {0, 0, 0, 1});
      header.insert(header.end(), unit.begin(), unit.end());
    }
  }
  return !header.empty();
}

// An HEVC decoder configuration record's parameter sets, as avcParameters() gives H.264's: 22
// bytes of profile and level, then arrays, each the type of its units and how many there are.
inline bool hevcParameters(const std::vector<uint8_t> &config, std::vector<uint8_t> &header,
                           int &lengthSize) {
  Bytes record(config);
  record.skip(21);
  lengthSize = (record.u8() & 0x3) + 1;
  auto arrays = record.u8();
  for (int array = 0; array < arrays; ++array) {
    record.skip(1);
    auto units = record.u16();
    for (int index = 0; index < units; ++index) {
      auto size = record.u16();
      auto unit = record.bytes(size);
      if (record.failed()) {
        return false;
      }
      header.insert(header.end(), {0, 0, 0, 1});
      header.insert(header.end(), unit.begin(), unit.end());
    }
  }
  return !record.failed() && !header.empty();
}

// A sample's units, each after a length of `lengthSize` bytes, each after a start code instead,
// as far as the lengths hold.
inline std::vector<uint8_t> startCodes(const std::vector<uint8_t> &sample, int lengthSize) {
  std::vector<uint8_t> stream;
  stream.reserve(sample.size() + 16);
  size_t at = 0;
  while (sample.size() - at > static_cast<size_t>(lengthSize)) {
    size_t size = 0;
    for (int index = 0; index < lengthSize; ++index) {
      size = (size << 8) | sample[at++];
    }
    if (size == 0 || size > sample.size() - at) {
      break;
    }
    stream.insert(stream.end(), {0, 0, 0, 1});
    stream.insert(stream.end(), sample.begin() + static_cast<ptrdiff_t>(at),
                  sample.begin() + static_cast<ptrdiff_t>(at + size));
    at += size;
  }
  return stream;
}
} // namespace desktop::media
