#include <ui/fonts.h>
#include <window/geometry.h>

// Separate from fonts.cpp, which decides which family to use; this sizes one, so the build
// machine's tests can use it with the tree's fonts.
namespace desktop::ui {
std::unique_ptr<Faces> Faces::open(std::string_view family, uint32_t size, uint32_t scale,
                                   bool figures) {
  std::unique_ptr<Faces> faces(new Faces());
  auto pixels = window::pixelsFor(size, scale);
  faces->text_ = drawing::Text::open(family, false, pixels);
  faces->heading_ = drawing::Text::open(family, true, pixels);
  if (!faces->text_ || !faces->heading_) {
    return nullptr;
  }
  if (figures) {
    faces->figures_ = drawing::Text::open(family, true, window::pixelsFor(kFigureSize, scale));
    if (faces->figures_) {
      faces->figureTop_ = faces->figures_->inkTop('0');
    }
  }
  faces->scale_ = scale;
  return faces;
}

float Faces::measure(std::string_view value) const {
  return scale_ ? static_cast<float>(text_->measure(value)) * 120.0f / scale_ : 0.0f;
}
} // namespace desktop::ui
