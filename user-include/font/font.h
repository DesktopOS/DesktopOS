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

// Font loading and glyph rasterization for Terminal and Compositor.
// Text uses one glyph per codepoint; shaping is unsupported, limiting complex-script
// rendering. See library/font/README.md.
namespace desktop::font {

// Font data owned elsewhere. A Face reads it without copying, so it must outlive the face (for
// example catalog.cpp's mapping, or a test's array).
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

// Font face at one pixel size, owning a FreeType face and cached glyph bitmaps.
// Use a separate Face for each size.
class Export Face {
public:
  // Opens a face over caller-owned data. `pixels` is the em size; a line's height is the ascent
  // above that. Empty if the data is not a supported font or the size cannot be set.
  static std::unique_ptr<Face> open(Bytes data, uint32_t pixels);

  ~Face();
  Face(const Face &) = delete;
  Face &operator=(const Face &) = delete;

  const Metrics &metrics() const { return metrics_; }

  // The rasterized glyph for a codepoint, cached. Null only if the face cannot render at all; a
  // codepoint without an outline gets glyph zero, the replacement box every font provides.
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
  // Opens a font by its file name without extension, "NotoSans-Bold", from /User/Fonts if it is
  // there and /Desktop/Fonts otherwise. Null if neither has it, which callers must handle, since a
  // program that cannot draw text is still a program. See library/font/README.md.
  static std::unique_ptr<Font> open(std::string_view name);

  ~Font();
  Font(const Font &) = delete;
  Font &operator=(const Font &) = delete;

  Bytes bytes() const { return bytes_; }

  // A face at an em size in pixels. Null if the font cannot be set to that size.
  std::unique_ptr<Face> at(uint32_t pixels) const { return Face::open(bytes_, pixels); }

private:
  Font(Bytes bytes, size_t length) : bytes_(bytes), length_(length) {}

  Bytes bytes_;

  // The mapping length to unmap: the mapping rounded up to whole pages, not bytes_.size.
  size_t length_ = 0;
};

// The width of `text` in pixels, one glyph per codepoint.
Export uint32_t measure(Face &face, std::string_view text);

// The width with `codepoint` appended, as callers fitting text into a width ask repeatedly.
Export uint32_t measure(Face &face, char32_t codepoint);

} // namespace desktop::font
