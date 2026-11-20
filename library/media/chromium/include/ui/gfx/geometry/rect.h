// Chromium's gfx::Rect: a rectangle of a Size at a Point.
#pragma once
#include <string>
#include <ui/gfx/geometry/point.h>
#include <ui/gfx/geometry/size.h>

namespace gfx {
class Rect {
public:
  constexpr Rect() = default;
  constexpr Rect(int width, int height) : size_(width, height) {}
  constexpr Rect(int x, int y, int width, int height) : origin_(x, y), size_(width, height) {}
  constexpr explicit Rect(const Size &size) : size_(size) {}
  constexpr Rect(const Point &origin, const Size &size) : origin_(origin), size_(size) {}

  constexpr int x() const { return origin_.x(); }
  constexpr int y() const { return origin_.y(); }
  constexpr int width() const { return size_.width(); }
  constexpr int height() const { return size_.height(); }
  constexpr int right() const { return x() + width(); }
  constexpr int bottom() const { return y() + height(); }
  constexpr const Point &origin() const { return origin_; }
  constexpr const Size &size() const { return size_; }
  constexpr void set_size(const Size &size) { size_ = size; }
  constexpr bool IsEmpty() const { return size_.IsEmpty(); }
  constexpr bool Contains(const Rect &other) const {
    return other.x() >= x() && other.right() <= right() && other.y() >= y() &&
           other.bottom() <= bottom();
  }
  constexpr bool operator==(const Rect &) const = default;
  std::string ToString() const {
    return std::to_string(x()) + "," + std::to_string(y()) + " " + size_.ToString();
  }

private:
  Point origin_;
  Size size_;
};
} // namespace gfx
