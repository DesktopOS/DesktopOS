#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <drawing/skia.h>
#include <memory>
#include <string>
#include <string_view>
#include <ui/appearance.h>
#include <ui/controls.h>
#include <vector>

namespace desktop::ui {

// The installed font families' names, sorted, or only those with fixed-pitch faces, for a setting
// that chooses one. Read from drawing::installedFonts() the first time they are asked for.
Export std::vector<std::string> installedFamilies(bool fixedPitch);

// The text ui::paint draws with at one scale: regular labels, the same with tabular figures for
// numbers that line up (drawing::Figures), same-sized bold headings, bold display text at twice the
// size, and smaller bold figures for numbers inside pictures, such as the battery's percentage.
class Export Faces {
public:
  // The figures' size in logical units. Fixed rather than an appearance setting, because it is the
  // size the battery's picture (icons/controls/battery.svg) is drawn to hold.
  static constexpr uint32_t kFigureSize = 11;

  // Text in the installed `family`. `size` is Appearance::ui's, in logical units, and `scale` is in
  // 120ths. Null if the family is not installed. Without `figures`, pictures that hold numbers are
  // drawn without them. `monospace` is the fixed-width font, Appearance::monospace, which an editor
  // draws in; without it, or when its family is not installed, there is none.
  static std::unique_ptr<Faces> open(std::string_view family, uint32_t size, uint32_t scale,
                                     bool figures = true, const Font *monospace = nullptr);

  drawing::Text &text() { return *text_; }
  drawing::Text &tabular() { return *tabular_; }
  drawing::Text &heading() { return *heading_; }
  drawing::Text &display() { return *display_; }
  drawing::Text *figures() { return figures_.get(); }
  drawing::Text *monospace() { return monospace_.get(); }
  uint32_t scale() const { return scale_; }

  // The cell the fixed-width face lays text out in, in logical units, as Tree::cell takes it: a
  // character's advance and the distance between baselines. Eight by sixteen without one.
  Cell cell() const;

  // The span from the text face's ascent to its descent that library/ui/style.md's metrics hold:
  // Noto Sans's at 12 units, a unit smaller than the default font, which grows them by one. The
  // host test checks it against the font.
  static constexpr float kFittedSpan = 16.344f;

  // How much taller than that the text face's span is, in whole logical units, as Tree::textGrowth
  // takes it: zero for Noto Sans at 12 units and anything smaller, and the same at every scale,
  // since text is sized exactly. Rounded to the nearest unit, which leaves a row at least a unit
  // more than the span.
  float growth() const { return growth_; }

  // How far a figure's ink rises above the baseline, in pixels, for centring figures by their ink
  // rather than by the face's ascent, which leaves room for accents above them.
  int32_t figureTop() const { return figureTop_; }

  // The width of `value` in logical units, as Tree::measure takes it.
  float measure(std::string_view value) const;
  // The same in the tabular face, and in the face of a label `style`.
  float measureTabular(std::string_view value) const;
  float measure(std::string_view value, LabelStyle style) const;

private:
  Faces() = default;

  std::unique_ptr<drawing::Text> text_;
  std::unique_ptr<drawing::Text> tabular_;
  std::unique_ptr<drawing::Text> heading_;
  std::unique_ptr<drawing::Text> display_;
  std::unique_ptr<drawing::Text> figures_;
  std::unique_ptr<drawing::Text> monospace_;
  uint32_t scale_ = 0;
  int32_t figureTop_ = 0;
  float growth_ = 0;
};

// Faces::growth for text in `family` at `size` logical units, without sizing the other faces: for
// reserving room for a row of the toolkit's controls before anything draws it, as the compositor
// reserves the shell's bar. Zero if the family is not installed.
Export float textGrowth(std::string_view family, uint32_t size);

// The family to draw `font` with: its own if it is installed, and `fallback`'s otherwise, as when
// the user's settings name a family that is not installed or has been removed. See
// library/drawing/README.md#text for where fonts are found.
Export std::string installedFamily(const Font &font, const Font &fallback);

// The installed family an Appearance names for controls, and the text sized from it for each
// window scale in use.
class Export Fonts {
public:
  // Takes Appearance::ui, falling back to the default family when it is not installed, and
  // Appearance::monospace in the same way. False if neither UI family is.
  bool open(const Appearance &appearance);

  // Follows a changed appearance. A family that is not installed keeps the current one; either way
  // the text is sized again at the next at().
  void restyle(const Appearance &appearance);

  // The text at `scale`, in 120ths, sized the first time a scale is asked for and kept until the
  // appearance changes, so windows on outputs at different scales do not size it again in turn.
  // Null if it cannot be.
  Faces *at(uint32_t scale);

  // The text at() last returned, without sizing it. Null before the first and after a restyle.
  // Measure with at() where the scale is known: another window may have asked for another since.
  Faces *current() { return current_; }

  // Counts the text at() has sized, so a caller can tell when text measures differently.
  uint64_t generation() const { return generation_; }

  // Faces::growth for the font, which is the same at every scale: for sizing a window or popup
  // to its rows before it is drawn. Sizes the text at one scale if none has been. Zero if it
  // cannot be.
  float growth();

private:
  std::string family_;
  uint32_t size_ = 0;
  Font monospace_;
  std::vector<std::unique_ptr<Faces>> faces_;
  Faces *current_ = nullptr;
  uint64_t generation_ = 0;
};
} // namespace desktop::ui
