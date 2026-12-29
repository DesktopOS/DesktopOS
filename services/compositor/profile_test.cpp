/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Display profile tests
 *   Desktop Compositor
 **********************************************************/
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "profile.h"

using namespace desktop::compositor;
using namespace desktop::display::color;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

// A display profile written by hand, as ICC v2 lays one out: the header, the tag table and each
// tag, big-endian, every tag four-byte aligned.
class Writer {
public:
  void tag(const char *signature, std::vector<uint8_t> data) {
    tags_.push_back({signature, std::move(data)});
  }

  std::vector<uint8_t> profile(const char *space = "RGB ") const {
    std::vector<uint8_t> bytes(128, 0);
    auto put32 = [&](size_t at, uint32_t value) {
      for (int shift = 24, index = 0; shift >= 0; shift -= 8, ++index) {
        bytes[at + index] = static_cast<uint8_t>(value >> shift);
      }
    };
    auto putText = [&](size_t at, const char *text) {
      for (size_t index = 0; index < 4; ++index) {
        bytes[at + index] = static_cast<uint8_t>(text[index]);
      }
    };
    put32(8, 0x02100000);
    putText(12, "mntr");
    putText(16, space);
    putText(20, "XYZ ");
    putText(36, "acsp");
    // The D50 illuminant.
    put32(68, 0x0000f6d6);
    put32(72, 0x00010000);
    put32(76, 0x0000d32d);
    auto tableAt = bytes.size();
    bytes.resize(bytes.size() + 4 + 12 * tags_.size());
    put32(tableAt, static_cast<uint32_t>(tags_.size()));
    for (size_t index = 0; index < tags_.size(); ++index) {
      while (bytes.size() % 4) {
        bytes.push_back(0);
      }
      auto offset = bytes.size();
      bytes.insert(bytes.end(), tags_[index].data.begin(), tags_[index].data.end());
      auto entry = tableAt + 4 + 12 * index;
      putText(entry, tags_[index].signature);
      put32(entry + 4, static_cast<uint32_t>(offset));
      put32(entry + 8, static_cast<uint32_t>(tags_[index].data.size()));
    }
    while (bytes.size() % 4) {
      bytes.push_back(0);
    }
    put32(0, static_cast<uint32_t>(bytes.size()));
    return bytes;
  }

private:
  struct Tag {
    const char *signature;
    std::vector<uint8_t> data;
  };
  std::vector<Tag> tags_;
};

void append32(std::vector<uint8_t> &bytes, uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    bytes.push_back(static_cast<uint8_t>(value >> shift));
  }
}

void appendText(std::vector<uint8_t> &bytes, const char *text) {
  bytes.insert(bytes.end(), text, text + 4);
}

uint32_t fixed(double value) {
  return static_cast<uint32_t>(static_cast<int32_t>(std::lround(value * 65536)));
}

std::vector<uint8_t> xyz(double x, double y, double z) {
  std::vector<uint8_t> bytes;
  appendText(bytes, "XYZ ");
  append32(bytes, 0);
  append32(bytes, fixed(x));
  append32(bytes, fixed(y));
  append32(bytes, fixed(z));
  return bytes;
}

// A gamma as curv's one u8Fixed8 entry: 563/256, about 2.2.
std::vector<uint8_t> gamma() {
  std::vector<uint8_t> bytes;
  appendText(bytes, "curv");
  append32(bytes, 0);
  append32(bytes, 1);
  bytes.push_back(563 >> 8);
  bytes.push_back(563 & 0xff);
  return bytes;
}

// vcgt's formula: red up to 0.9, green and blue as they are.
std::vector<uint8_t> dimRed() {
  std::vector<uint8_t> bytes;
  appendText(bytes, "vcgt");
  append32(bytes, 0);
  append32(bytes, 1);
  for (double most : {0.9, 1.0, 1.0}) {
    append32(bytes, fixed(1));
    append32(bytes, fixed(0));
    append32(bytes, fixed(most));
  }
  return bytes;
}

// sRGB's matrix adapted to D50, as its ICC profiles carry it.
Writer srgbLike() {
  Writer writer;
  writer.tag("rXYZ", xyz(0.4361, 0.2225, 0.0139));
  writer.tag("gXYZ", xyz(0.3851, 0.7169, 0.0971));
  writer.tag("bXYZ", xyz(0.1431, 0.0606, 0.7141));
  writer.tag("wtpt", xyz(0.9642, 1.0, 0.8249));
  writer.tag("rTRC", gamma());
  writer.tag("gTRC", gamma());
  writer.tag("bTRC", gamma());
  return writer;
}
} // namespace

int main() {
  auto plain = srgbLike();
  auto read = profile::read(plain.profile(), "sRGB-like.icc");
  auto *color = std::get_if<Characterization>(&read);
  check("a matrix and curves profile is read", color != nullptr);
  if (!color) {
    printf("  %s\n", std::get<std::string>(read).c_str());
  } else {
    check("it is the profile's", (color->source == Source::kProfile) && !color->named &&
                                     (color->profile == "sRGB-like.icc"));
    check("it is used as it is, without calibration", !color->approximated && !color->calibrated);
    check("its primaries are sRGB's, adapted back to D65", near(color->primaries, kSrgb, 0.002));
    auto toSelf = conversion(kSrgb, *color);
    check("sRGB converts to it as nearly the identity",
          toSelf && std::abs(toSelf->rows[0][0] - 1) < 0.002 &&
              std::abs(toSelf->rows[1][1] - 1) < 0.002 && std::abs(toSelf->rows[0][1]) < 0.002);
    check("its curve has kCurvePoints points a channel",
          color->curve && (color->curve->size() == 3 * kCurvePoints));
    if (color->curve) {
      // A half, encoded for gamma 563/256.
      constexpr auto kHalf = kCurvePoints / 2;
      auto expected = std::pow(double(kHalf) / (kCurvePoints - 1), 256.0 / 563);
      auto got = (*color->curve)[kHalf] / 65535.0;
      check("its curve inverts the gamma", std::abs(got - expected) < 0.0005);
      check("its curve ends at one", (*color->curve)[kCurvePoints - 1] == 65535);
    }
  }

  auto calibrated = srgbLike();
  calibrated.tag("vcgt", dimRed());
  auto withCurves = profile::read(calibrated.profile(), "calibrated.icc");
  auto *dimmed = std::get_if<Characterization>(&withCurves);
  check("a profile with vcgt is calibrated", dimmed && dimmed->calibrated);
  if (dimmed && dimmed->curve) {
    // 0.9 in s15Fixed16 is a step short of it in sixteen bits.
    check("its red ends at 0.9 and its green at one",
          (std::abs((*dimmed->curve)[kCurvePoints - 1] - 0.9 * 65535) <= 1) &&
              ((*dimmed->curve)[2 * kCurvePoints - 1] == 65535));
  }

  // vcgt's table: one channel of three 16-bit entries, for every channel.
  std::vector<uint8_t> table;
  appendText(table, "vcgt");
  append32(table, 0);
  append32(table, 0);
  table.insert(table.end(), {0, 1, 0, 3, 0, 2, 0x00, 0x00, 0x40, 0x00, 0xff, 0xff});
  auto parsed = profile::calibration(table);
  check("a vcgt table is read", parsed.has_value());
  if (parsed) {
    check("its middle entry is a quarter",
          std::abs(parsed->apply(1, 0.5) - 0x4000 / 65535.0) < 1e-9);
    check("between entries it is interpolated",
          std::abs(parsed->apply(2, 0.25) - 0x2000 / 65535.0) < 1e-6);
  }

  check("bytes that are no profile are refused",
        std::holds_alternative<std::string>(profile::read(std::vector<uint8_t>(200, 7), "x")));
  check("a profile of another color space is refused",
        std::holds_alternative<std::string>(profile::read(plain.profile("GRAY"), "gray.icc")));

  if (failures) {
    printf("%d profile check%s failed.\n", failures, failures == 1 ? "" : "s");
    return 1;
  }
  return 0;
}
