/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reading a compiled icon set
 *   Desktop Drawing Library
 **********************************************************/
#include <drawing/icons.h>
#include <drawing/pixels.h>

#include "include/core/SkData.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkPathUtils.h"
#include "include/pathops/SkPathOps.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <sys/mman.h>

// The file-independent part of icon support, so it compiles for the build machine; installed.cpp
// finds sets under /Desktop/Icons. The format is written by tools/mkicons.py and described in
// icons/README.md.
namespace desktop::drawing {
namespace {

constexpr char kMagic[4] = {'D', 'I', 'C', 'N'};
constexpr uint32_t kVersion = 3;
constexpr uint32_t kNoRole = 0xffffffff;

constexpr size_t kHeaderSize = 52;
constexpr size_t kIconSize = 48;
constexpr size_t kRoleSize = 8;
constexpr size_t kAnchorSize = 24;
constexpr size_t kLayerSize = 32;
constexpr size_t kPictureSize = 16;
constexpr size_t kPathHeaderSize = 8;

enum Verb : uint8_t { kMove, kLine, kQuad, kCubic, kClose };
constexpr uint8_t kPointsOf[] = {1, 1, 2, 3, 0};

struct Header {
  uint32_t size;
  uint32_t iconCount;
  uint32_t icons;
  uint32_t roleCount;
  uint32_t roles;
  uint32_t layerCount;
  uint32_t layers;
  uint32_t anchorCount;
  uint32_t anchors;
  uint32_t pictureCount;
  uint32_t pictures;
};

struct IconRecord {
  uint32_t name;
  uint32_t nameLength;
  float width;
  float height;
  float hotspotX;
  float hotspotY;
  uint32_t firstLayer;
  uint32_t layerCount;
  uint32_t firstAnchor;
  uint32_t anchorCount;
  uint32_t firstPicture;
  uint32_t pictureCount;
};

struct PictureRecord {
  uint32_t width;
  uint32_t height;
  uint32_t pixels;
  uint32_t length;
};

struct LayerRecord {
  uint8_t style;
  uint8_t fillRule;
  uint8_t cap;
  uint8_t join;
  uint32_t color;
  uint32_t role;
  float width;
  float miter;
  uint32_t path;
  uint32_t clip;
  uint8_t clipRule;
};

// Little-endian fields at any alignment. Every caller checks the range first.
template <typename T> T read(std::span<const uint8_t> bytes, size_t offset) {
  T value;
  std::memcpy(&value, bytes.data() + offset, sizeof(T));
  return value;
}

bool fits(std::span<const uint8_t> bytes, uint64_t offset, uint64_t length) {
  return offset <= bytes.size() && length <= bytes.size() - offset;
}

Header header(std::span<const uint8_t> bytes) {
  return {read<uint32_t>(bytes, 8),  read<uint32_t>(bytes, 12), read<uint32_t>(bytes, 16),
          read<uint32_t>(bytes, 20), read<uint32_t>(bytes, 24), read<uint32_t>(bytes, 28),
          read<uint32_t>(bytes, 32), read<uint32_t>(bytes, 36), read<uint32_t>(bytes, 40),
          read<uint32_t>(bytes, 44), read<uint32_t>(bytes, 48)};
}

IconRecord icon(std::span<const uint8_t> bytes, const Header &top, size_t index) {
  auto at = top.icons + index * kIconSize;
  return {read<uint32_t>(bytes, at),      read<uint32_t>(bytes, at + 4),
          read<float>(bytes, at + 8),     read<float>(bytes, at + 12),
          read<float>(bytes, at + 16),    read<float>(bytes, at + 20),
          read<uint32_t>(bytes, at + 24), read<uint32_t>(bytes, at + 28),
          read<uint32_t>(bytes, at + 32), read<uint32_t>(bytes, at + 36),
          read<uint32_t>(bytes, at + 40), read<uint32_t>(bytes, at + 44)};
}

PictureRecord picture(std::span<const uint8_t> bytes, const Header &top, size_t index) {
  auto at = top.pictures + index * kPictureSize;
  return {read<uint32_t>(bytes, at), read<uint32_t>(bytes, at + 4), read<uint32_t>(bytes, at + 8),
          read<uint32_t>(bytes, at + 12)};
}

// Whether `pixels` are a picture's, `width` by `height`, premultiplied: no color above its alpha,
// which drawing them as premultiplied relies on.
bool checkPixels(uint32_t width, uint32_t height, std::span<const uint8_t> pixels) {
  if (width == 0 || height == 0 || width > Picture::kMaximumPicture ||
      height > Picture::kMaximumPicture || pixels.size() != size_t{width} * height * 4) {
    return false;
  }
  for (size_t at = 0; at < pixels.size(); at += 4) {
    auto alpha = pixels[at + 3];
    if (pixels[at] > alpha || pixels[at + 1] > alpha || pixels[at + 2] > alpha) {
      return false;
    }
  }
  return true;
}

LayerRecord layer(std::span<const uint8_t> bytes, const Header &top, size_t index) {
  auto at = top.layers + index * kLayerSize;
  return {
      read<uint8_t>(bytes, at),       read<uint8_t>(bytes, at + 1),  read<uint8_t>(bytes, at + 2),
      read<uint8_t>(bytes, at + 3),   read<uint32_t>(bytes, at + 4), read<uint32_t>(bytes, at + 8),
      read<float>(bytes, at + 12),    read<float>(bytes, at + 16),   read<uint32_t>(bytes, at + 20),
      read<uint32_t>(bytes, at + 24), read<uint8_t>(bytes, at + 28)};
}

std::string_view text(std::span<const uint8_t> bytes, uint32_t offset, uint32_t length) {
  return {reinterpret_cast<const char *>(bytes.data() + offset), length};
}

// Where a path's points begin: after its verbs, padded to four bytes.
size_t pointsOf(uint32_t offset, uint32_t verbs) {
  return offset + kPathHeaderSize + ((verbs + 3u) & ~3u);
}

bool checkPath(std::span<const uint8_t> bytes, uint32_t offset) {
  if (offset < kHeaderSize || !fits(bytes, offset, kPathHeaderSize)) {
    return false;
  }
  auto verbs = read<uint32_t>(bytes, offset);
  auto points = read<uint32_t>(bytes, offset + 4);
  auto first = static_cast<uint64_t>(offset) + kPathHeaderSize + ((uint64_t{verbs} + 3) & ~3ull);
  if (!fits(bytes, offset + kPathHeaderSize, verbs) ||
      !fits(bytes, first, uint64_t{points} * 2 * sizeof(float))) {
    return false;
  }

  uint64_t needed = 0;
  for (uint32_t index = 0; index < verbs; ++index) {
    auto verb = bytes[offset + kPathHeaderSize + index];
    if (verb > kClose || (index == 0 && verb != kMove)) {
      return false;
    }
    needed += kPointsOf[verb];
  }
  if (needed != points) {
    return false;
  }

  for (uint64_t index = 0; index < uint64_t{points} * 2; ++index) {
    if (!std::isfinite(read<float>(bytes, first + index * sizeof(float)))) {
      return false;
    }
  }
  return true;
}

SkPath buildPath(std::span<const uint8_t> bytes, uint32_t offset, SkPathFillType fill) {
  auto verbs = read<uint32_t>(bytes, offset);
  auto points = pointsOf(offset, verbs);
  auto next = [&] {
    SkPoint point{read<float>(bytes, points), read<float>(bytes, points + 4)};
    points += 8;
    return point;
  };

  SkPathBuilder builder(fill);
  for (uint32_t index = 0; index < verbs; ++index) {
    switch (bytes[offset + kPathHeaderSize + index]) {
    case kMove:
      builder.moveTo(next());
      break;
    case kLine:
      builder.lineTo(next());
      break;
    case kQuad: {
      auto control = next();
      builder.quadTo(control, next());
      break;
    }
    case kCubic: {
      auto first = next();
      auto second = next();
      builder.cubicTo(first, second, next());
      break;
    }
    default:
      builder.close();
      break;
    }
  }
  return builder.detach();
}

SkPathFillType fillFor(uint8_t rule) {
  return rule ? SkPathFillType::kEvenOdd : SkPathFillType::kWinding;
}

bool finite(float value) { return std::isfinite(value); }

} // namespace

Palette &Palette::set(std::string_view role, SkColor color) {
  for (auto &[name, existing] : colors_) {
    if (name == role) {
      existing = color;
      return *this;
    }
  }
  colors_.emplace_back(role, color);
  return *this;
}

std::optional<SkColor> Palette::find(std::string_view role) const {
  for (const auto &[name, color] : colors_) {
    if (name == role) {
      return color;
    }
  }
  return std::nullopt;
}

std::optional<SkRect> Icon::anchor(std::string_view name) const {
  for (const auto &[named, rectangle] : anchors_) {
    if (named == name) {
      return rectangle;
    }
  }
  return std::nullopt;
}

void Icon::draw(SkCanvas &canvas, const Palette &palette) const {
  if (!pictures_.empty()) {
    // The pixels the icon's width covers on the device, however the canvas is scaled or rotated.
    auto covered = canvas.getTotalMatrix().mapVector(size_.width(), 0).length();
    auto chosen = pictures_.back();
    for (const auto &picture : pictures_) {
      if (static_cast<float>(picture->width()) >= covered - 0.5f) {
        chosen = picture;
        break;
      }
    }
    SkPaint paint;
    paint.setAntiAlias(true);
    canvas.drawImageRect(chosen, SkRect::MakeSize(size_),
                         SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), &paint);
    return;
  }

  for (const auto &layer : layers_) {
    draw(canvas, layer, palette);
  }
}

void Icon::draw(SkCanvas &canvas, const Layer &layer, const Palette &palette) {
  SkAutoCanvasRestore restore(&canvas, layer.clip.has_value());
  if (layer.clip) {
    canvas.clipPath(*layer.clip, SkClipOp::kIntersect, true);
  }
  canvas.drawPath(layer.path, layer.painted(palette));
}

// A role takes its color from the palette and its opacity from the icon, where the compiler stored
// the SVG's opacity.
SkPaint Icon::Layer::painted(const Palette &palette) const {
  auto result = paint;
  if (!role.empty()) {
    if (auto chosen = palette.find(role)) {
      result.setColor(
          SkColorSetA(*chosen, SkColorGetA(*chosen) * SkColorGetA(paint.getColor()) / 255));
    }
  }
  return result;
}

void Icon::drawAligned(SkCanvas &canvas, const Palette &palette) const {
  PixelGrid grid(canvas);
  if (!grid.aligned() || !pictures_.empty()) {
    draw(canvas, palette);
    return;
  }

  for (const auto &layer : layers_) {
    SkRect area;
    bool closed = false;
    if (layer.clip || !layer.path.isRect(&area, &closed) || !closed) {
      draw(canvas, layer, palette);
      continue;
    }

    auto paint = layer.painted(palette);
    paint.setAntiAlias(false);
    if (paint.getStyle() == SkPaint::kFill_Style) {
      canvas.drawRect(grid.within(size_, area), paint);
      continue;
    }

    // An outline is what lies between its outer edge and one a whole number of pixels inside it,
    // the same number on every side.
    auto width = paint.getStrokeWidth();
    auto outer = grid.within(size_, area.makeOutset(width / 2, width / 2));
    auto inner = outer.makeInset(grid.width(width), grid.height(width));
    SkPathBuilder ring(SkPathFillType::kEvenOdd);
    ring.addRect(outer);
    if (!inner.isEmpty()) {
      ring.addRect(inner);
    }
    paint.setStyle(SkPaint::kFill_Style);
    canvas.drawPath(ring.detach(), paint);
  }
}

SkPath Icon::silhouette() const {
  if (!pictures_.empty()) {
    return SkPath::Rect(SkRect::MakeSize(size_));
  }
  SkOpBuilder builder;
  for (const auto &layer : layers_) {
    if (SkColorGetA(layer.paint.getColor()) == 0) {
      continue;
    }
    auto covered = layer.paint.getStyle() == SkPaint::kFill_Style
                       ? layer.path
                       : skpathutils::FillPathWithPaint(layer.path, layer.paint);
    if (layer.clip) {
      covered = Op(covered, *layer.clip, kIntersect_SkPathOp).value_or(covered);
    }
    builder.add(covered, kUnion_SkPathOp);
  }
  // Empty when the path operations fail on degenerate geometry.
  return builder.resolve().value_or(SkPath());
}

std::unique_ptr<Icons> Icons::copy(std::span<const uint8_t> bytes) {
  std::unique_ptr<Icons> set(new Icons());
  set->owned_.assign(bytes.begin(), bytes.end());
  set->bytes_ = set->owned_;
  if (!set->check()) {
    return nullptr;
  }
  return set;
}

Icons::~Icons() {
  if (mapping_ != nullptr) {
    munmap(mapping_, mapped_);
  }
}

bool Icons::check() {
  if (bytes_.size() < kHeaderSize || std::memcmp(bytes_.data(), kMagic, sizeof(kMagic)) != 0 ||
      read<uint32_t>(bytes_, 4) != kVersion) {
    return false;
  }

  auto top = header(bytes_);
  if (top.size != bytes_.size() || !fits(bytes_, top.icons, uint64_t{top.iconCount} * kIconSize) ||
      !fits(bytes_, top.roles, uint64_t{top.roleCount} * kRoleSize) ||
      !fits(bytes_, top.layers, uint64_t{top.layerCount} * kLayerSize) ||
      !fits(bytes_, top.anchors, uint64_t{top.anchorCount} * kAnchorSize) ||
      !fits(bytes_, top.pictures, uint64_t{top.pictureCount} * kPictureSize)) {
    return false;
  }

  for (uint32_t index = 0; index < top.pictureCount; ++index) {
    auto record = picture(bytes_, top, index);
    if (record.pixels < kHeaderSize || !fits(bytes_, record.pixels, record.length) ||
        !checkPixels(record.width, record.height, bytes_.subspan(record.pixels, record.length))) {
      return false;
    }
  }

  // Each icon's anchors are sorted by name, like the icons, and every rectangle is finite and not
  // inverted.
  for (uint32_t index = 0; index < top.anchorCount; ++index) {
    auto at = top.anchors + index * kAnchorSize;
    auto length = read<uint32_t>(bytes_, at + 4);
    if (length == 0 || !fits(bytes_, read<uint32_t>(bytes_, at), length)) {
      return false;
    }
    for (size_t field = 8; field < kAnchorSize; field += 4) {
      auto value = read<float>(bytes_, at + field);
      if (!finite(value) || (field >= 16 && value < 0)) {
        return false;
      }
    }
  }

  for (uint32_t index = 0; index < top.roleCount; ++index) {
    auto at = top.roles + index * kRoleSize;
    if (!fits(bytes_, read<uint32_t>(bytes_, at), read<uint32_t>(bytes_, at + 4))) {
      return false;
    }
  }

  for (uint32_t index = 0; index < top.layerCount; ++index) {
    auto record = layer(bytes_, top, index);
    if (record.style > 1 || record.fillRule > 1 || record.cap > 2 || record.join > 2 ||
        record.clipRule > 1 || (record.role != kNoRole && record.role >= top.roleCount) ||
        !finite(record.width) || record.width < 0 || !finite(record.miter) || record.miter < 0 ||
        !checkPath(bytes_, record.path) || (record.clip != 0 && !checkPath(bytes_, record.clip))) {
      return false;
    }
  }

  // Strictly sorted by bytes, so find() can binary search.
  std::string_view previous;
  for (uint32_t index = 0; index < top.iconCount; ++index) {
    auto record = icon(bytes_, top, index);
    if (record.nameLength == 0 || !fits(bytes_, record.name, record.nameLength) ||
        !finite(record.width) || !finite(record.height) || record.width <= 0 ||
        record.height <= 0 || !finite(record.hotspotX) || !finite(record.hotspotY) ||
        uint64_t{record.firstLayer} + record.layerCount > top.layerCount ||
        uint64_t{record.firstAnchor} + record.anchorCount > top.anchorCount ||
        uint64_t{record.firstPicture} + record.pictureCount > top.pictureCount ||
        (record.layerCount != 0 && record.pictureCount != 0)) {
      return false;
    }
    // Narrowest first, each wider than the last, so draw() finds the one to use in order.
    for (uint32_t index = 1; index < record.pictureCount; ++index) {
      if (picture(bytes_, top, record.firstPicture + index).width <=
          picture(bytes_, top, record.firstPicture + index - 1).width) {
        return false;
      }
    }
    std::string_view previousAnchor;
    for (uint32_t anchor = 0; anchor < record.anchorCount; ++anchor) {
      auto at = top.anchors + (record.firstAnchor + anchor) * kAnchorSize;
      auto named = text(bytes_, read<uint32_t>(bytes_, at), read<uint32_t>(bytes_, at + 4));
      if (anchor > 0 && !(previousAnchor < named)) {
        return false;
      }
      previousAnchor = named;
    }
    auto name = text(bytes_, record.name, record.nameLength);
    if (index > 0 && !(previous < name)) {
      return false;
    }
    previous = name;
  }

  count_ = top.iconCount;
  return true;
}

std::string_view Icons::name(size_t index) const {
  if (index >= count_) {
    return {};
  }
  auto record = icon(bytes_, header(bytes_), index);
  return text(bytes_, record.name, record.nameLength);
}

std::optional<Icon> Icons::find(std::string_view wanted) const {
  size_t low = 0;
  size_t high = count_;
  while (low < high) {
    auto middle = low + (high - low) / 2;
    auto found = name(middle);
    if (found < wanted) {
      low = middle + 1;
    } else if (wanted < found) {
      high = middle;
    } else {
      low = middle;
      high = middle;
      break;
    }
  }
  if (low >= count_ || name(low) != wanted) {
    return std::nullopt;
  }

  auto top = header(bytes_);
  auto record = icon(bytes_, top, low);

  Icon result;
  result.size_ = SkSize::Make(record.width, record.height);
  result.hotspot_ = {record.hotspotX, record.hotspotY};
  result.layers_.reserve(record.layerCount);

  for (uint32_t index = 0; index < record.layerCount; ++index) {
    auto source = layer(bytes_, top, record.firstLayer + index);
    Icon::Layer built;
    built.path = buildPath(bytes_, source.path, fillFor(source.fillRule));
    if (source.clip != 0) {
      built.clip = buildPath(bytes_, source.clip, fillFor(source.clipRule));
    }
    if (source.role != kNoRole) {
      auto at = top.roles + source.role * kRoleSize;
      built.role = text(bytes_, read<uint32_t>(bytes_, at), read<uint32_t>(bytes_, at + 4));
    }

    built.paint.setAntiAlias(true);
    built.paint.setColor(source.color);
    if (source.style == 1) {
      built.paint.setStyle(SkPaint::kStroke_Style);
      built.paint.setStrokeWidth(source.width);
      built.paint.setStrokeMiter(source.miter);
      built.paint.setStrokeCap(static_cast<SkPaint::Cap>(source.cap));
      built.paint.setStrokeJoin(static_cast<SkPaint::Join>(source.join));
    }
    result.layers_.push_back(std::move(built));
  }

  for (uint32_t index = 0; index < record.pictureCount; ++index) {
    auto source = picture(bytes_, top, record.firstPicture + index);
    auto info = SkImageInfo::Make(static_cast<int>(source.width), static_cast<int>(source.height),
                                  kBGRA_8888_SkColorType, kPremul_SkAlphaType);
    auto image = SkImages::RasterFromData(
        info, SkData::MakeWithCopy(bytes_.data() + source.pixels, source.length),
        size_t{source.width} * 4);
    if (image) {
      result.pictures_.push_back(image->withDefaultMipmaps());
    }
  }

  for (uint32_t index = 0; index < record.anchorCount; ++index) {
    auto at = top.anchors + (record.firstAnchor + index) * kAnchorSize;
    result.anchors_.emplace_back(
        text(bytes_, read<uint32_t>(bytes_, at), read<uint32_t>(bytes_, at + 4)),
        SkRect::MakeXYWH(read<float>(bytes_, at + 8), read<float>(bytes_, at + 12),
                         read<float>(bytes_, at + 16), read<float>(bytes_, at + 20)));
  }
  return result;
}

std::vector<uint8_t> Icons::pictured(std::string_view name, SkSize size,
                                     std::span<const Picture> pictures) {
  std::vector<Picture> sorted(pictures.begin(), pictures.end());
  std::ranges::sort(sorted, {}, &Picture::width);
  for (size_t index = 0; index < sorted.size(); ++index) {
    if (!checkPixels(sorted[index].width, sorted[index].height, sorted[index].pixels) ||
        (index > 0 && sorted[index].width == sorted[index - 1].width)) {
      return {};
    }
  }
  if (name.empty() || sorted.empty() || !finite(size.width()) || !finite(size.height()) ||
      size.width() <= 0 || size.height() <= 0) {
    return {};
  }

  // The header, one icon, its pictures, their pixels, each a multiple of four bytes, then the name.
  auto picturesAt = kHeaderSize + kIconSize;
  auto pixelsAt = picturesAt + sorted.size() * kPictureSize;
  auto nameAt = pixelsAt;
  for (const auto &each : sorted) {
    nameAt += each.pixels.size();
  }
  std::vector<uint8_t> bytes(nameAt + name.size());
  auto put = [&](size_t offset, auto value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
  };

  std::memcpy(bytes.data(), kMagic, sizeof(kMagic));
  put(4, kVersion);
  put(8, static_cast<uint32_t>(bytes.size()));
  put(12, uint32_t{1});
  put(16, static_cast<uint32_t>(kHeaderSize));
  // No roles, layers or anchors: an empty table anywhere in the file.
  for (size_t field = 20; field < 44; field += 8) {
    put(field, uint32_t{0});
    put(field + 4, static_cast<uint32_t>(kHeaderSize));
  }
  put(44, static_cast<uint32_t>(sorted.size()));
  put(48, static_cast<uint32_t>(picturesAt));

  auto icon = kHeaderSize;
  put(icon, static_cast<uint32_t>(nameAt));
  put(icon + 4, static_cast<uint32_t>(name.size()));
  put(icon + 8, size.width());
  put(icon + 12, size.height());
  put(icon + 16, 0.0f);
  put(icon + 20, 0.0f);
  put(icon + 24, uint32_t{0});
  put(icon + 28, uint32_t{0});
  put(icon + 32, uint32_t{0});
  put(icon + 36, uint32_t{0});
  put(icon + 40, uint32_t{0});
  put(icon + 44, static_cast<uint32_t>(sorted.size()));

  auto pixels = pixelsAt;
  for (size_t index = 0; index < sorted.size(); ++index) {
    auto at = picturesAt + index * kPictureSize;
    put(at, sorted[index].width);
    put(at + 4, sorted[index].height);
    put(at + 8, static_cast<uint32_t>(pixels));
    put(at + 12, static_cast<uint32_t>(sorted[index].pixels.size()));
    std::memcpy(bytes.data() + pixels, sorted[index].pixels.data(), sorted[index].pixels.size());
    pixels += sorted[index].pixels.size();
  }
  std::memcpy(bytes.data() + nameAt, name.data(), name.size());
  return bytes;
}
} // namespace desktop::drawing
