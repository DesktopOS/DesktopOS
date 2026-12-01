#include "include/core/SkFontMetrics.h"
#include <algorithm>
#include <cmath>
#include <ui/fonts.h>
#include <window/geometry.h>

// Separate from fonts.cpp, which decides which family to use; this sizes one, so the build
// machine's tests can use it with the tree's fonts.
namespace desktop::ui {
namespace {
// How much taller than Faces::kFittedSpan the span from `text`'s ascent to its descent is, in whole
// logical units, for text sized for `scale`.
float growthOf(const drawing::Text &text, uint32_t scale) {
  SkFontMetrics metrics;
  text.font().getMetrics(&metrics);
  auto span = (metrics.fDescent - metrics.fAscent) * static_cast<float>(window::kUnitScale) /
              static_cast<float>(scale);
  return std::max(0.0f, std::round(span - Faces::kFittedSpan));
}
} // namespace

float textGrowth(std::string_view family, uint32_t size) {
  auto text = drawing::Text::open(family, false, window::emPixels(size, window::kUnitScale));
  return text ? growthOf(*text, window::kUnitScale) : 0;
}

std::unique_ptr<Faces> Faces::open(std::string_view family, uint32_t size, uint32_t scale,
                                   bool figures, const Font *monospace) {
  std::unique_ptr<Faces> faces(new Faces());
  auto pixels = window::emPixels(size, scale);
  faces->text_ = drawing::Text::open(family, false, pixels);
  faces->tabular_ = drawing::Text::open(family, false, pixels, drawing::Figures::Tabular);
  faces->heading_ = drawing::Text::open(family, true, pixels);
  faces->display_ = drawing::Text::open(family, true, window::emPixels(2 * size, scale),
                                        drawing::Figures::Tabular);
  if (!faces->text_ || !faces->tabular_ || !faces->heading_ || !faces->display_) {
    return nullptr;
  }
  if (figures) {
    faces->figures_ = drawing::Text::open(family, true, window::emPixels(kFigureSize, scale));
    if (faces->figures_) {
      faces->figureTop_ = faces->figures_->inkTop('0');
    }
  }
  if (monospace) {
    faces->monospace_ = drawing::Text::open(monospace->family, monospace->bold,
                                            window::emPixels(monospace->size, scale));
  }
  faces->scale_ = scale;
  faces->growth_ = growthOf(*faces->text_, scale);
  return faces;
}

Cell Faces::cell() const {
  if (!monospace_ || !scale_) {
    return {};
  }
  const auto &metrics = monospace_->metrics();
  return {static_cast<float>(metrics.advance) * 120.0f / scale_,
          static_cast<float>(metrics.lineHeight) * 120.0f / scale_};
}

float Faces::measure(std::string_view value) const {
  return scale_ ? static_cast<float>(text_->measure(value)) * 120.0f / scale_ : 0.0f;
}

float Faces::measureTabular(std::string_view value) const {
  return scale_ ? static_cast<float>(tabular_->measure(value)) * 120.0f / scale_ : 0.0f;
}

float Faces::measure(std::string_view value, LabelStyle style) const {
  auto &face = style == LabelStyle::Heading   ? *heading_
               : style == LabelStyle::Tabular ? *tabular_
               : style == LabelStyle::Display ? *display_
                                              : *text_;
  return scale_ ? static_cast<float>(face.measure(value)) * 120.0f / scale_ : 0.0f;
}
} // namespace desktop::ui
