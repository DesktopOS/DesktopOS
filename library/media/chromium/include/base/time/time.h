// Chromium's TimeDelta, which its media code keeps with a picture: a signed count of microseconds.
#pragma once
#include <compare>
#include <cstdint>

namespace base {
class TimeDelta {
public:
  constexpr TimeDelta() = default;
  static constexpr TimeDelta FromMicroseconds(int64_t microseconds) {
    return TimeDelta(microseconds);
  }
  constexpr int64_t InMicroseconds() const { return microseconds_; }
  constexpr int64_t InMilliseconds() const { return microseconds_ / 1000; }
  constexpr bool is_zero() const { return microseconds_ == 0; }
  constexpr auto operator<=>(const TimeDelta &) const = default;
  constexpr TimeDelta operator+(TimeDelta other) const {
    return TimeDelta(microseconds_ + other.microseconds_);
  }
  constexpr TimeDelta operator-(TimeDelta other) const {
    return TimeDelta(microseconds_ - other.microseconds_);
  }

private:
  constexpr explicit TimeDelta(int64_t microseconds) : microseconds_(microseconds) {}
  int64_t microseconds_ = 0;
};

constexpr TimeDelta Microseconds(int64_t microseconds) {
  return TimeDelta::FromMicroseconds(microseconds);
}
constexpr TimeDelta Milliseconds(int64_t milliseconds) {
  return TimeDelta::FromMicroseconds(milliseconds * 1000);
}
} // namespace base
