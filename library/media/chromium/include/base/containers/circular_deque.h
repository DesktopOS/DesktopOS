// Chromium's circular_deque, as std::deque, whose interface it shares.
#pragma once
#include <deque>

namespace base {
template <typename T> using circular_deque = std::deque<T>;
} // namespace base
