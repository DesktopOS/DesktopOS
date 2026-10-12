#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <drawing/skia.h>
#include <font/font.h>
#include <memory>
#include <string>
#include <string_view>
#include <ui/appearance.h>

namespace desktop::ui {

// The faces ui::paint draws with at one scale: regular labels, same-sized bold headings, and
// smaller bold figures for numbers inside pictures, such as the battery's percentage.
class Export Faces {
public:
  // The figures' size in logical units. Fixed rather than an appearance setting, because it is the
  // size the battery's picture (icons/controls/battery.svg) is drawn to hold.
  static constexpr uint32_t kFigureSize = 11;

  // Faces over caller-owned regular and bold font data, which must outlive them. `size` is
  // Appearance::ui's, in logical units, and `scale` is in 120ths. Null if regular text cannot
  // be sized. With no usable bold data, headings use regular text and figures are omitted.
  static std::unique_ptr<Faces> open(font::Bytes text, font::Bytes figures, uint32_t size,
                                     uint32_t scale);

  drawing::Text &text() { return *text_; }
  drawing::Text &heading() { return heading_ ? *heading_ : *text_; }
  drawing::Text *figures() { return figures_.get(); }
  uint32_t scale() const { return scale_; }

  // How far a figure's ink rises above the baseline, in pixels, for centring figures by their ink
  // rather than by the face's ascent, which leaves room for accents above them.
  int32_t figureTop() const { return figureTop_; }

  // The width of `value` in logical units, as Tree::measure takes it.
  float measure(std::string_view value) const;

private:
  Faces() = default;

  // Each Text reads its face, so the faces are declared first and destroyed last.
  std::unique_ptr<font::Face> textFace_;
  std::unique_ptr<font::Face> headingFace_;
  std::unique_ptr<font::Face> figuresFace_;
  std::unique_ptr<drawing::Text> text_;
  std::unique_ptr<drawing::Text> heading_;
  std::unique_ptr<drawing::Text> figures_;
  uint32_t scale_ = 0;
  int32_t figureTop_ = 0;
};

// Opens the installed file for `font`, or for `fallback` when that will not open, as when the
// user's settings name a family that is not installed or has been removed. Null only if neither
// opens. See library/font/README.md for where fonts are found.
Export std::unique_ptr<font::Font> openInstalled(const Font &font, const Font &fallback);

// The installed fonts an Appearance names, and the faces sized from them for a window's scale.
class Export Fonts {
public:
  // Opens Appearance::ui and the same family in bold. False if the UI font will not open.
  // Without bold, headings use regular text and figures are omitted.
  bool open(const Appearance &appearance);

  // Follows a changed appearance. A new family reopens both fonts, keeping the old ones if the new
  // UI font will not open; either way the faces are sized again at the next at().
  void restyle(const Appearance &appearance);

  // The faces at `scale`, in 120ths, sized again when the scale or the appearance has changed.
  // Null if they cannot be sized.
  Faces *at(uint32_t scale);

  // The faces at() last returned, without sizing them. Null before the first and after a restyle.
  Faces *current() { return faces_.get(); }

  // Counts the faces at() has sized, so a caller can tell when text measures differently.
  uint64_t generation() const { return generation_; }

private:
  std::string file_;
  uint32_t size_ = 0;
  std::unique_ptr<font::Font> text_;
  std::unique_ptr<font::Font> figures_;

  // Declared after the fonts it reads, so it is destroyed first.
  std::unique_ptr<Faces> faces_;
  uint64_t generation_ = 0;
};
} // namespace desktop::ui
