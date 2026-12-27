#include "include/core/SkBlendMode.h"
#include "include/core/SkPaint.h"
#include "include/core/SkSamplingOptions.h"
#include <algorithm>
#include <cmath>
#include <ui/control.h>
#include <ui/image.h>

// A picture the application has in hand, drawn to fit. See ui/image.h.
namespace desktop::ui {
namespace {

// Where a picture `width` by `height` units at its largest goes in `room`: as large as fits, at
// most that unless it is to `grow`, centered, and on whole device pixels so one drawn at its own
// size stays sharp. It grows only where the room is a unit or more larger than it both ways, so
// a room rounded up to whole units around it leaves it at its own size.
SkRect fitted(float width, float height, Rect room, float scale, bool grow) {
  auto shrink = std::min(room.width / width, room.height / height);
  if (!grow || room.width - width < 1 || room.height - height < 1) {
    shrink = std::min(shrink, 1.0f);
  }
  auto across = std::round(width * shrink * scale) / scale;
  auto down = std::round(height * shrink * scale) / scale;
  auto x = std::round((room.x + (room.width - across) / 2) * scale) / scale;
  auto y = std::round((room.y + (room.height - down) / 2) * scale) / scale;
  return SkRect::MakeXYWH(x, y, across, down);
}

class ImageControl : public Control {
public:
  ImageControl(sk_sp<SkImage> picture, ImageSize size, std::shared_ptr<Embedded> embedded = {})
      : picture_(std::move(picture)), size_(size), embedded_(std::move(embedded)) {}

  // Says where the picture is, in the window's pixels, for its embedded surface to go over it, and
  // tells the tree it laid one out, for the host to embed it.
  void arranged(Tree &tree, Node &node) const override {
    if (!embedded_ || !picture_ || node.bounds.width <= 0 || node.bounds.height <= 0) {
      return;
    }
    auto scale = tree.scale();
    auto [width, height] = largest(scale);
    auto area = fitted(width, height, node.bounds, scale, size_ == ImageSize::Fit);
    auto pixel = [scale](float value) {
      return static_cast<uint32_t>(std::max(0L, std::lround(value * scale)));
    };
    auto left = pixel(area.left()), top = pixel(area.top());
    auto right = pixel(area.right()), bottom = pixel(area.bottom());
    embedded_->area = {static_cast<int32_t>(left), static_cast<int32_t>(top),
                       right > left ? right - left : 0, bottom > top ? bottom - top : 0};
    embedded_->arranged = true;
    tree.embeds(embedded_);
  }
  Role role() const override { return Role::Icon; }
  sk_sp<SkImage> image(const Tree &, const Node &) const override {
    // What another program draws there instead is not the application's to give.
    return embedded_ && embedded_->showing ? nullptr : picture_;
  }
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    if (auto shown = image(tree, node)) {
      result.image = {.identity = shown->uniqueID(),
                      .width = static_cast<uint32_t>(shown->width()),
                      .height = static_cast<uint32_t>(shown->height())};
    }
    return result;
  }
  bool focusable() const override { return false; }

  // Its largest size, or as much of its height as the width offered leaves room for.
  Size measure(const Tree &tree, const Node &, Constraints constraints) const override {
    if (!picture_) {
      return {0, 0};
    }
    auto [width, height] = largest(tree.scale());
    auto across = std::min(width, constraints.maxWidth);
    return {width, across < width ? height * across / width : height};
  }

  void paint(Painter &p, const Tree &, const Node &node, const Shown &) const override {
    if (!picture_ || node.bounds.width <= 0 || node.bounds.height <= 0) {
      return;
    }
    auto scale = p.scale();
    auto [width, height] = largest(scale);
    auto area = fitted(width, height, node.bounds, scale, size_ == ImageSize::Fit);
    // The surface beneath the window shows what the other program draws there instead, through
    // pixels left transparent.
    if (embedded_ && embedded_->showing) {
      SkPaint clear;
      clear.setBlendMode(SkBlendMode::kClear);
      p.canvas.drawRect(area, clear);
      return;
    }
    // A pixel to a device pixel needs no filtering; anything else is smoothed, with mipmaps for a
    // picture drawn much smaller than it is.
    auto exact = std::lround(area.width() * scale) == picture_->width() &&
                 std::lround(area.height() * scale) == picture_->height();
    auto sampling = exact ? SkSamplingOptions(SkFilterMode::kNearest)
                          : SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear);
    p.canvas.drawImageRect(picture_, area, sampling);
  }

private:
  // The most it is drawn at, in logical units, at `scale` device pixels to a unit, but for one
  // drawn to fit: its content length.
  Size largest(float scale) const {
    auto width = static_cast<float>(picture_->width());
    auto height = static_cast<float>(picture_->height());
    if (size_ != ImageSize::Unit && scale > 0) {
      return {width / scale, height / scale};
    }
    return {width, height};
  }

  sk_sp<SkImage> picture_;
  ImageSize size_;
  std::shared_ptr<Embedded> embedded_;
};
} // namespace

Element image(std::string key, sk_sp<SkImage> picture, std::string name, ImageSize size) {
  Element element;
  element.key = std::move(key);
  element.label = std::move(name);
  element.control = std::make_shared<ImageControl>(std::move(picture), size);
  return element;
}

Element image(std::string key, sk_sp<SkImage> picture, std::string name, ImageSize size,
              std::shared_ptr<Embedded> embedded) {
  Element element;
  element.key = std::move(key);
  element.label = std::move(name);
  element.control = std::make_shared<ImageControl>(std::move(picture), size, std::move(embedded));
  return element;
}
} // namespace desktop::ui
