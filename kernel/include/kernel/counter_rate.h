/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Converting between a counter and microseconds
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/time.h>
#include <cstdint>

namespace desktop::kernel {

// How fast a counter runs, which need not be a whole number of counts a microsecond. Reads every
// count as zero microseconds until it is given a rate.
class CounterRate {
public:
  constexpr CounterRate() = default;

  // `hertz` is above a million and below 2^63: a slower counter cannot tell microseconds apart.
  explicit constexpr CounterRate(uint64_t hertz) : hertz_(hertz) {
    // 2^64 * 1000000 / hertz a bit at a time, since the kernel has no 128-bit division. Rounded up,
    // so that a whole number of microseconds' counts reads as that number and not one less.
    uint64_t remainder = kMicroseconds;
    for (int bit = 0; bit < 64; ++bit) {
      remainder <<= 1;
      multiplier_ <<= 1;
      if (remainder >= hertz) {
        remainder -= hertz;
        multiplier_ |= 1;
      }
    }
    multiplier_ += (remainder != 0);
  }

  constexpr bool known() const { return hertz_ != 0; }
  constexpr uint64_t hertz() const { return hertz_; }

  // What counterMicroseconds takes, for the clock page.
  constexpr uint64_t multiplier() const { return multiplier_; }

  // The whole microseconds `counts` take.
  constexpr uint64_t microseconds(uint64_t counts) const {
    return counterMicroseconds(counts, multiplier_);
  }

  // The fewest counts that take `microseconds`, which is below a century or so.
  constexpr uint64_t counts(uint64_t microseconds) const {
    auto part = (microseconds % kMicroseconds) * hertz_;
    return (microseconds / kMicroseconds) * hertz_ + (part + kMicroseconds - 1) / kMicroseconds;
  }

private:
  static constexpr uint64_t kMicroseconds = 1000000;

  uint64_t hertz_ = 0;
  uint64_t multiplier_ = 0;
};
} // namespace desktop::kernel
