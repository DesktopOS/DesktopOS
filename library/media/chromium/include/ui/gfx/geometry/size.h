// Chromium's gfx::Size: a width and height, never negative.
#pragma once
#include <algorithm>
#include <base/numerics/checked_math.h>
#include <string>

namespace gfx {
class Size {
public:
  constexpr Size() = default;
  constexpr Size(int width, int height)
      : width_(std::max(width, 0)), height_(std::max(height, 0)) {}
  constexpr int width() const { return width_; }
  constexpr int height() const { return height_; }
  constexpr void set_width(int width) { width_ = std::max(width, 0); }
  constexpr void set_height(int height) { height_ = std::max(height, 0); }
  constexpr void SetSize(int width, int height) {
    set_width(width);
    set_height(height);
  }
  // Each of the width and height as large as `other`'s, if that is larger.
  constexpr void SetToMax(const Size &other) {
    width_ = std::max(width_, other.width_);
    height_ = std::max(height_, other.height_);
  }
  constexpr bool IsEmpty() const { return width_ == 0 || height_ == 0; }
  constexpr int GetArea() const { return GetCheckedArea().ValueOrDie(); }
  constexpr base::CheckedNumeric<int> GetCheckedArea() const {
    return base::CheckedNumeric<int>(width_) * height_;
  }
  constexpr uint64_t Area64() const { return uint64_t(width_) * uint64_t(height_); }
  constexpr bool operator==(const Size &) const = default;
  std::string ToString() const { return std::to_string(width_) + "x" + std::to_string(height_); }

private:
  int width_ = 0, height_ = 0;
};
} // namespace gfx
