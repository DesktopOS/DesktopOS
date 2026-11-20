// Chromium's queue, a std::queue of a circular_deque.
#pragma once
#include <base/containers/circular_deque.h>
#include <queue>

namespace base {
template <typename T> using queue = std::queue<T, circular_deque<T>>;
} // namespace base
