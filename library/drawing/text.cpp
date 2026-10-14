#include "include/core/SkImage.h"
#include "include/core/SkPixmap.h"
#include <drawing/skia.h>
#include <text/utf8.h>
#include <unordered_map>

namespace desktop::drawing {
struct Text::State {
  struct Mask {
    sk_sp<SkImage> image;
    int32_t left = 0;
    int32_t top = 0;
    uint32_t advance = 0;
  };
  font::Face &face;
  std::unordered_map<char32_t, Mask> masks;
  bool failed = false;
};
Text::Text(font::Face &face) : state_(std::make_unique<State>(State{face, {}, false})) {}
Text::~Text() = default;
int32_t Text::measure(std::string_view text) const {
  int32_t width = 0;
  for (size_t offset = 0; offset < text.size();) {
    if (auto glyph = state_->face.glyph(desktop::text::next(text, offset))) {
      width += glyph->advance;
    }
  }
  return width;
}
const font::Metrics &Text::metrics() const { return state_->face.metrics(); }
bool Text::valid() const { return !state_->failed; }

int32_t Text::draw(SkCanvas &canvas, char32_t codepoint, int32_t pen, int32_t baseline,
                   SkColor color) {
  auto found = state_->masks.find(codepoint);
  if (found == state_->masks.end()) {
    const auto *glyph = state_->face.glyph(codepoint);
    if (!glyph) {
      return pen;
    }
    State::Mask kept{{}, glyph->left, glyph->top, glyph->advance};
    if (glyph->width && glyph->height) {
      SkPixmap mask(SkImageInfo::MakeA8(glyph->width, glyph->height), glyph->coverage,
                    glyph->width);
      kept.image = SkImages::RasterFromPixmapCopy(mask);
      if (!kept.image) {
        state_->failed = true;
        return pen;
      }
    }
    found = state_->masks.emplace(codepoint, std::move(kept)).first;
  }
  const auto &mask = found->second;
  if (mask.image) {
    SkPaint paint;
    paint.setColor(color);
    canvas.drawImage(mask.image, pen + mask.left, baseline - mask.top, SkSamplingOptions(), &paint);
  }
  return pen + mask.advance;
}
int32_t Text::draw(SkCanvas &canvas, std::string_view text, int32_t pen, int32_t baseline,
                   SkColor color) {
  for (size_t offset = 0; offset < text.size();) {
    pen = draw(canvas, desktop::text::next(text, offset), pen, baseline, color);
  }
  return pen;
}
} // namespace desktop::drawing
