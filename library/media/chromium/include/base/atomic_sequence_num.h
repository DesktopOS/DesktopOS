// Chromium's AtomicSequenceNumber: numbers given out in order, from any thread.
#pragma once
#include <atomic>

namespace base {
class AtomicSequenceNumber {
public:
  int GetNext() { return next_.fetch_add(1, std::memory_order_relaxed); }

private:
  std::atomic<int> next_{0};
};
} // namespace base
