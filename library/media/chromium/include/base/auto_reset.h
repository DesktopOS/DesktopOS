// Chromium's AutoReset: sets a variable, and puts back what it held when it leaves its scope.
#pragma once
#include <utility>

namespace base {
template <typename T> class AutoReset {
public:
  template <typename U>
  AutoReset(T *scoped, U &&value)
      : scoped_(scoped), original_(std::exchange(*scoped, std::forward<U>(value))) {}
  AutoReset(const AutoReset &) = delete;
  AutoReset &operator=(const AutoReset &) = delete;
  ~AutoReset() { *scoped_ = std::move(original_); }

private:
  T *scoped_;
  T original_;
};
template <typename T, typename U> AutoReset(T *, U &&) -> AutoReset<T>;
} // namespace base
