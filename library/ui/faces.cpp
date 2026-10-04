#include <ui/fonts.h>
#include <window/geometry.h>

// Separate from fonts.cpp because it opens nothing, so the build machine's tests can use it with
// font data they read themselves.
namespace desktop::ui {
std::unique_ptr<Faces> Faces::open(font::Bytes text, font::Bytes figures, uint32_t size,
                                   uint32_t scale) {
  std::unique_ptr<Faces> faces(new Faces());
  faces->textFace_ = font::Face::open(text, window::pixelsFor(size, scale));
  if (!faces->textFace_) {
    return nullptr;
  }
  faces->text_ = std::make_unique<drawing::Text>(*faces->textFace_);
  if (figures.data) {
    faces->headingFace_ = font::Face::open(figures, window::pixelsFor(size, scale));
    if (faces->headingFace_) {
      faces->heading_ = std::make_unique<drawing::Text>(*faces->headingFace_);
    }
    faces->figuresFace_ = font::Face::open(figures, window::pixelsFor(kFigureSize, scale));
  }
  if (faces->figuresFace_) {
    faces->figures_ = std::make_unique<drawing::Text>(*faces->figuresFace_);
    if (const auto *zero = faces->figuresFace_->glyph('0')) {
      faces->figureTop_ = zero->top;
    }
  }
  faces->scale_ = scale;
  return faces;
}

float Faces::measure(std::string_view value) const {
  return scale_ ? static_cast<float>(text_->measure(value)) * 120.0f / scale_ : 0.0f;
}
} // namespace desktop::ui
