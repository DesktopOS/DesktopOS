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

// libfont.so: the bytes of a font file at one end and coverage in somebody's buffer at the other.
//
// The Compositor draws a caption with this and the Console draws its cells with it, and neither has
// an outline or a rasterizer in it any more. What is deliberately not here is shaping -- one glyph
// per codepoint, advances from the face -- which is enough for a window title and is what a
// terminal grid requires. See library/font/README.md.
namespace desktop::font {

using desktop::window::Rectangle;

// Font data somebody else owns. A Face reads through this and never copies it, so whatever the
// bytes are in has to outlive the face: catalog.cpp's mapping is one, and a test's array is
// another.
struct Bytes {
  const uint8_t *data = nullptr;
  size_t size = 0;
};

// What a face is, in whole pixels at the size it was opened at.
//
// `ascent` and `descent` are both positive and are measured from the baseline, up and down. A line
// of text occupies `ascent + descent`, and `lineHeight` is what to add to one baseline to reach the
// next -- which is the same or larger, the difference being the gap the designer asked for.
//
// `advance` is the widest advance in the face. For a monospaced face it is every glyph's advance
// and is what a cell is; for a proportional one it is a bound and nothing more.
struct Metrics {
  uint32_t ascent = 0;
  uint32_t descent = 0;
  uint32_t lineHeight = 0;
  uint32_t advance = 0;
};

// One rasterized glyph. Coverage, not colour: `width * height` bytes with no padding between rows,
// 0 the paper and 255 the ink. What a caller does with that is its own -- the Compositor mixes it
// into a gradient and the Console mixes it into a cell.
//
// `left` and `top` place the coverage against the pen: `left` is how far right of the pen its first
// column is, and `top` how far above the baseline its first row is. Both are signed, because a
// glyph can begin left of the pen and can hang below the baseline.
//
// A glyph with no ink -- a space -- has a zero width and height and still carries its advance.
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

// A face at a size, which is what FreeType calls a face with a size set on it.
//
// One size, not a family: opening the same file at two sizes is two of these. That is what makes a
// glyph's coverage something to keep -- asked for twice, it is drawn once and the second caller
// gets the first one's bitmap.
//
// Not copyable, because it owns FreeType's handle for the face. open() hands back a unique_ptr, so
// there is nothing to move either.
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

// A font file, mapped, and the faces made from it.
//
// The mapping is what a process keeps: it is read-only, off a volume mounted read-only, so the
// pages under it are the file's own and are shared with every other process that opened the same
// font. A Face is made against those bytes and is per size, which is why the two are separate --
// the Console remakes its face when the window's scale changes and does not remap the file to do
// it.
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

// Draws `text` in `colour`, mixing each glyph's coverage into what is already there.
//
// `pen` is where the first glyph's advance begins and `baseline` is the row the glyphs sit on --
// not the top of the text, which is `baseline - metrics().ascent`. Both are signed so that text
// scrolled or clipped off the top left still places the glyphs that remain.
//
// Nothing outside `clip` is written, and `clip` is met with the target's own bounds before
// anything is. Returns where the pen ended, so a caller drawing in pieces continues from it.
Export int32_t draw(const Target &into, Face &face, std::string_view text, int32_t pen,
                    int32_t baseline, uint32_t colour, const Rectangle &clip);

// One codepoint of the same.
Export int32_t draw(const Target &into, Face &face, char32_t codepoint, int32_t pen,
                    int32_t baseline, uint32_t colour, const Rectangle &clip);

// One pixel of it, exposed because it is the whole of what "drawing text" does to a buffer and
// because a caller that has its own reason to mix two colours -- a caption gradient, a cursor --
// should not write the arithmetic a second time.
//
// Each channel apart: a coverage applied to two colours as one number is a colour that carries the
// red into the green.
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
