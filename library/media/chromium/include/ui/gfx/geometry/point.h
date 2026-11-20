// Chromium's gfx::Point.
#pragma once

namespace gfx {
class Point {
public:
  constexpr Point() = default;
  constexpr Point(int x, int y) : x_(x), y_(y) {}
  constexpr int x() const { return x_; }
  constexpr int y() const { return y_; }
  constexpr bool operator==(const Point &) const = default;

private:
  int x_ = 0, y_ = 0;
};
} // namespace gfx
