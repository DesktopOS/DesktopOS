/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Display profiles
 *   Desktop Compositor
 **********************************************************/
#include "profile.h"

#include <cmath>
#include <memory>
#include <vector>

#include "modules/skcms/skcms.h"

namespace desktop::compositor::profile {
namespace {

uint32_t bigEndian32(const uint8_t *at) {
  return (uint32_t{at[0]} << 24) | (uint32_t{at[1]} << 16) | (uint32_t{at[2]} << 8) | at[3];
}

uint16_t bigEndian16(const uint8_t *at) { return static_cast<uint16_t>((at[0] << 8) | at[1]); }

double s15Fixed16(const uint8_t *at) { return static_cast<int32_t>(bigEndian32(at)) / 65536.0; }

// skcms's curve at `x`, a parametric function or a table of 8- or 16-bit big-endian entries.
double evaluate(const skcms_Curve &curve, double x) {
  if (!curve.table_entries) {
    return skcms_TransferFunction_eval(&curve.parametric, static_cast<float>(x));
  }
  auto last = curve.table_entries - 1;
  auto at = (x <= 0 ? 0.0 : (x >= 1 ? 1.0 : x)) * last;
  auto below = static_cast<uint32_t>(at);
  auto above = below < last ? below + 1 : below;
  auto entry = [&](uint32_t index) {
    return curve.table_8 ? curve.table_8[index] / 255.0
                         : bigEndian16(curve.table_16 + 2 * index) / 65535.0;
  };
  auto part = at - below;
  return entry(below) * (1 - part) + entry(above) * part;
}

// A tag's bytes, from the table after the 128-byte header: a count, then each tag's signature,
// offset and size. skcms finds tags too but does not export how.
std::span<const uint8_t> tagOf(std::span<const uint8_t> bytes, uint32_t signature) {
  if (bytes.size() < 132) {
    return {};
  }
  auto count = bigEndian32(bytes.data() + 128);
  for (uint32_t index = 0; (index < count) && (132 + 12 * (size_t{index} + 1) <= bytes.size());
       ++index) {
    const auto *entry = bytes.data() + 132 + 12 * size_t{index};
    auto offset = bigEndian32(entry + 4);
    auto size = bigEndian32(entry + 8);
    if ((bigEndian32(entry) == signature) && (offset <= bytes.size()) &&
        (size <= bytes.size() - offset)) {
      return bytes.subspan(offset, size);
    }
  }
  return {};
}

// The value of a rising curve that gives `y`, by bisection; the curves of display profiles rise.
double invert(const skcms_Curve &curve, double y) {
  double low = 0, high = 1;
  for (int step = 0; step < 32; ++step) {
    auto middle = (low + high) / 2;
    (evaluate(curve, middle) < y ? low : high) = middle;
  }
  return (low + high) / 2;
}
} // namespace

double Calibration::apply(size_t channel, double value) const {
  value = value <= 0 ? 0 : (value >= 1 ? 1 : value);
  const auto &table = tables[channel];
  if (table.empty()) {
    return least[channel] + (most[channel] - least[channel]) * std::pow(value, gamma[channel]);
  }
  auto at = value * static_cast<double>(table.size() - 1);
  auto below = static_cast<size_t>(at);
  auto above = below + 1 < table.size() ? below + 1 : below;
  auto part = at - static_cast<double>(below);
  return table[below] * (1 - part) + table[above] * part;
}

// The tag: its signature, four reserved bytes, then the type, 0 for a table (channels, entries a
// channel and bytes an entry, then the entries channel by channel) or 1 for a formula (each
// channel's gamma, least and most in s15Fixed16).
std::optional<Calibration> calibration(std::span<const uint8_t> tag) {
  if (tag.size() < 12) {
    return std::nullopt;
  }
  Calibration calibration;
  auto type = bigEndian32(tag.data() + 8);
  if (type == 0) {
    if (tag.size() < 18) {
      return std::nullopt;
    }
    auto channels = bigEndian16(tag.data() + 12);
    auto entries = bigEndian16(tag.data() + 14);
    auto size = bigEndian16(tag.data() + 16);
    if (((channels != 1) && (channels != 3)) || (entries < 2) || ((size != 1) && (size != 2)) ||
        (tag.size() < 18 + size_t{channels} * entries * size)) {
      return std::nullopt;
    }
    const auto *data = tag.data() + 18;
    for (size_t channel = 0; channel < 3; ++channel) {
      auto from = channels == 1 ? 0 : channel;
      auto &table = calibration.tables[channel];
      table.reserve(entries);
      for (size_t entry = 0; entry < entries; ++entry) {
        const auto *at = data + (from * entries + entry) * size;
        table.push_back(size == 1 ? at[0] / 255.0 : bigEndian16(at) / 65535.0);
      }
    }
    return calibration;
  }
  if ((type == 1) && (tag.size() >= 12 + 36)) {
    for (size_t channel = 0; channel < 3; ++channel) {
      const auto *at = tag.data() + 12 + channel * 12;
      calibration.gamma[channel] = s15Fixed16(at);
      calibration.least[channel] = s15Fixed16(at + 4);
      calibration.most[channel] = s15Fixed16(at + 8);
    }
    return calibration;
  }
  return std::nullopt;
}

std::variant<display::color::Characterization, std::string> read(std::span<const uint8_t> bytes,
                                                                 std::string name) {
  using namespace display::color;
  skcms_ICCProfile profile;
  if (!skcms_Parse(bytes.data(), bytes.size(), &profile)) {
    return std::string("it is not an ICC profile skcms reads");
  }
  if (profile.data_color_space != skcms_Signature_RGB) {
    return std::string("it does not describe RGB");
  }

  auto exact = profile.has_toXYZD50 && profile.has_trc;
  auto usable = profile;
  if (!exact) {
    if (!skcms_MakeUsableAsDestinationWithSingleCurve(&usable) || !usable.has_toXYZD50 ||
        !usable.has_trc) {
      return std::string("skcms cannot approximate it as a matrix and curves");
    }
  }

  Characterization color;
  color.source = Source::kProfile;
  color.named.reset();
  color.profile = std::move(name);
  color.approximated = !exact;
  Matrix matrix;
  for (size_t row = 0; row < 3; ++row) {
    for (size_t column = 0; column < 3; ++column) {
      matrix.rows[row][column] = usable.toXYZD50.vals[row][column];
    }
  }
  if (!matrix.inverse()) {
    return std::string("its matrix has no inverse");
  }
  color.toXyzD50 = matrix;
  color.primaries = primariesOfD50(matrix);

  // Its calibration curves come from the profile as written, which an approximation may not keep.
  std::optional<Calibration> calibrated;
  constexpr uint32_t kVcgt = 0x76636774;
  if (auto tag = tagOf(bytes, kVcgt); !tag.empty()) {
    calibrated = calibration(tag);
  }
  color.calibrated = calibrated.has_value();

  auto curve = std::make_shared<std::vector<uint16_t>>(3 * kCurvePoints);
  for (size_t channel = 0; channel < 3; ++channel) {
    for (size_t point = 0; point < kCurvePoints; ++point) {
      auto linear = static_cast<double>(point) / (kCurvePoints - 1);
      auto encoded = invert(usable.trc[channel], linear);
      if (calibrated) {
        encoded = calibrated->apply(channel, encoded);
      }
      encoded = encoded <= 0 ? 0 : (encoded >= 1 ? 1 : encoded);
      (*curve)[channel * kCurvePoints + point] =
          static_cast<uint16_t>(std::lround(encoded * 65535));
    }
  }
  color.curve = std::move(curve);
  return color;
}
} // namespace desktop::compositor::profile
