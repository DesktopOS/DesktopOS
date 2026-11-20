// Chromium's callbacks, as std::function, with the members Chromium's give them.
#pragma once
#include <base/functional/callback_forward.h>
#include <functional>
#include <utility>

namespace base {
template <typename R, typename... A> class RepeatingCallback<R(A...)> {
public:
  RepeatingCallback() = default;
  RepeatingCallback(std::nullptr_t) {}
  template <typename F>
    requires std::is_invocable_r_v<R, F &, A...> &&
             (!std::is_same_v<std::remove_cvref_t<F>, RepeatingCallback>)
  RepeatingCallback(F function) : function_(std::move(function)) {}
  R Run(A... arguments) const { return function_(std::forward<A>(arguments)...); }
  bool is_null() const { return !function_; }
  explicit operator bool() const { return bool(function_); }
  void Reset() { function_ = nullptr; }

private:
  std::function<R(A...)> function_;
};

template <typename R, typename... A> class OnceCallback<R(A...)> {
public:
  OnceCallback() = default;
  OnceCallback(std::nullptr_t) {}
  template <typename F>
    requires std::is_invocable_r_v<R, F &, A...> &&
             (!std::is_same_v<std::remove_cvref_t<F>, OnceCallback>)
  OnceCallback(F function) : function_(std::move(function)) {}
  R Run(A... arguments) && {
    return std::exchange(function_, nullptr)(std::forward<A>(arguments)...);
  }
  bool is_null() const { return !function_; }
  explicit operator bool() const { return bool(function_); }
  void Reset() { function_ = nullptr; }

private:
  std::function<R(A...)> function_;
};
} // namespace base
