#include "include/core/SkSamplingOptions.h"
#include <algorithm>
#include <cmath>
#include <ui/control.h>
#include <ui/image.h>

// A picture the application has in hand, drawn to fit. See ui/image.h.
namespace desktop::ui {
namespace {

// Where a picture of `width` by `height` pixels goes in `room`: as large as fits, at most a pixel
// to a unit, centered, and on whole device pixels so one drawn at its own size stays sharp.
SkRect fitted(float width, float height, Rect room, float scale) {
  auto shrink = std::min({1.0f, room.width / width, room.height / height});
  auto across = std::round(width * shrink * scale) / scale;
  auto down = std::round(height * shrink * scale) / scale;
  auto x = std::round((room.x + (room.width - across) / 2) * scale) / scale;
  auto y = std::round((room.y + (room.height - down) / 2) * scale) / scale;
  return SkRect::MakeXYWH(x, y, across, down);
}

class ImageControl : public Control {
public:
  explicit ImageControl(sk_sp<SkImage> picture) : picture_(std::move(picture)) {}
  Role role() const override { return Role::Icon; }
  bool focusable() const override { return false; }

  // Its own size, or as much of its height as the width offered leaves room for.
  Size measure(const Tree &, const Node &, Constraints constraints) const override {
    if (!picture_) {
      return {0, 0};
    }
    auto width = static_cast<float>(picture_->width());
    auto height = static_cast<float>(picture_->height());
    auto across = std::min(width, constraints.maxWidth);
    return {width, across < width ? height * across / width : height};
  }

  void paint(Painter &p, const Tree &, const Node &node, const Shown &) const override {
    if (!picture_ || node.bounds.width <= 0 || node.bounds.height <= 0) {
      return;
    }
    auto scale = p.scale();
    auto area = fitted(static_cast<float>(picture_->width()),
                       static_cast<float>(picture_->height()), node.bounds, scale);
    // A pixel to a device pixel needs no filtering; anything else is smoothed, with mipmaps for a
    // picture drawn much smaller than it is.
    auto exact = std::lround(area.width() * scale) == picture_->width() &&
                 std::lround(area.height() * scale) == picture_->height();
    auto sampling = exact ? SkSamplingOptions(SkFilterMode::kNearest)
                          : SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear);
    p.canvas.drawImageRect(picture_, area, sampling);
  }

private:
  sk_sp<SkImage> picture_;
};
} // namespace

Element image(std::string key, sk_sp<SkImage> picture, std::string name) {
  Element element;
  element.key = std::move(key);
  element.label = std::move(name);
  element.control = std::make_shared<ImageControl>(std::move(picture));
  return element;
}
} // namespace desktop::ui
