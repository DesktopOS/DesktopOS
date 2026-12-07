// Abseil's Cleanup: a function run as it is destroyed, unless it is canceled.
#pragma once
#include <utility>

namespace absl {
template <typename F> class Cleanup {
public:
  Cleanup(F function) : function_(std::move(function)) {}
  Cleanup(const Cleanup &) = delete;
  Cleanup &operator=(const Cleanup &) = delete;
  ~Cleanup() {
    if (armed_) {
      function_();
    }
  }
  void Cancel() && { armed_ = false; }

private:
  F function_;
  bool armed_ = true;
};

template <typename F> Cleanup<F> MakeCleanup(F function) { return {std::move(function)}; }
} // namespace absl
