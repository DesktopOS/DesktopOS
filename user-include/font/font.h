/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Faces and glyphs
 *   Desktop Font Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <memory>
#include <string_view>
#include <window/geometry.h>

// Font loading and glyph rasterization for Console and Compositor.
// Text uses one glyph per codepoint; shaping is unsupported, limiting complex-script
// rendering. See library/font/README.md.
namespace desktop::font {

using desktop::window::Rectangle;

// Font data somebody else owns. A Face reads through this and never copies it, so whatever the
// bytes are in has to outlive the face: catalog.cpp's mapping is one, and a test's array is
// another.
struct Bytes {
  const uint8_t *data = nullptr;
  size_t size = 0;
};

// Metrics in pixels. Ascent and descent are positive distances above and below
// the baseline; lineHeight is the baseline spacing. Advance is the maximum glyph
// advance, used as cell width for monospaced faces.
struct Metrics {
  uint32_t ascent = 0;
  uint32_t descent = 0;
  uint32_t lineHeight = 0;
  uint32_t advance = 0;
};

// Rasterized glyph with tightly packed 8-bit coverage (0 transparent, 255 opaque).
// Signed left/top offsets place its upper-left corner right of the pen and above
// the baseline. Empty glyphs retain an advance even with zero width and height.
struct Glyph {
  int32_t left = 0;
  int32_t top = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t advance = 0;
  const uint8_t *coverage = nullptr;
};

// A destination somebody else owns, in the one opaque format the display has: little-endian
// 0xXXRRGGBB, with the top byte ignored. `stride` is in bytes and `width` in pixels, because a
// buffer's rows are spaced by whoever allocated it and are not always its width.
struct Target {
  uint32_t *pixels = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
};

// Font face at one pixel size, owning a FreeType face and cached glyph bitmaps.
// Use a separate Face for each size.
class Export Face {
public:
  // Over font data the caller keeps. `pixels` is the em size, which is the size a font is spoken of
  // in; the ascent above it is what a line actually takes. Empty for data that is not a font this
  // build reads, or a size the face cannot be set to.
  static std::unique_ptr<Face> open(Bytes data, uint32_t pixels);

  ~Face();
  Face(const Face &) = delete;
  Face &operator=(const Face &) = delete;

  const Metrics &metrics() const { return metrics_; }

  // The glyph for a codepoint, rasterized and kept. Null only for a face that cannot be rendered
  // from at all; a codepoint the face has no outline for gives the glyph at index zero, which is
  // the marked box every font puts there for exactly this.
  const Glyph *glyph(char32_t codepoint);

  uint32_t advance(char32_t codepoint);

private:
  struct State;

  explicit Face(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
  Metrics metrics_;
};

// Mapped font data shared by faces at different sizes. The read-only file pages
// can also be shared across processes.
class Export Font {
public:
  // By the name of the file under /Desktop/Fonts, without the extension: "NotoSans-Bold". Null for
  // a font that is not installed, which a caller has to survive -- the system volume is the only
  // place these come from and a program that cannot draw text is still a program.
  static std::unique_ptr<Font> open(std::string_view name);

  ~Font();
  Font(const Font &) = delete;
  Font &operator=(const Font &) = delete;

  Bytes bytes() const { return bytes_; }

  // A face at an em size in pixels. Null for a size this font cannot be set to.
  std::unique_ptr<Face> at(uint32_t pixels) const { return Face::open(bytes_, pixels); }

private:
  Font(Bytes bytes, size_t length) : bytes_(bytes), length_(length) {}

  Bytes bytes_;

  // What to unmap, which is the mapping rounded up to whole pages and so is not bytes_.size.
  size_t length_ = 0;
};

// How wide `text` is, in pixels, laid out one glyph per codepoint.
Export uint32_t measure(Face &face, std::string_view text);

// And what it would be with `codepoint` on the end, which is what a caller fitting a string into a
// width asks repeatedly.
Export uint32_t measure(Face &face, char32_t codepoint);

// Blends text at the signed pen position and baseline. Restricts writes to the
// intersection of clip and target bounds. Returns the final pen position.
Export int32_t draw(const Target &into, Face &face, std::string_view text, int32_t pen,
                    int32_t baseline, uint32_t colour, const Rectangle &clip);

// One codepoint of the same.
Export int32_t draw(const Target &into, Face &face, char32_t codepoint, int32_t pen,
                    int32_t baseline, uint32_t colour, const Rectangle &clip);

// Blends each RGB channel independently using 8-bit coverage.
constexpr uint32_t mix(uint32_t under, uint32_t over, uint8_t coverage) {
  if (coverage == 0) {
    return under;
  }
  if (coverage == 255) {
    return over;
  }

  uint32_t mixed = 0;
  for (uint32_t shift = 0; shift < 24; shift += 8) {
    auto from = (under >> shift) & 0xffu;
    auto to = (over >> shift) & 0xffu;

    // Weighted rather than stepped from `from`, so that neither operand is subtracted from the
    // other: a difference would be negative half the time, and integer division truncates towards
    // zero, which would round a channel that is falling differently from one that is rising. The
    // +127 is the rounding this arrangement can then do symmetrically.
    auto value = (from * (255u - coverage) + to * coverage + 127u) / 255u;
    mixed |= value << shift;
  }
  return mixed;
}
} // namespace desktop::font
