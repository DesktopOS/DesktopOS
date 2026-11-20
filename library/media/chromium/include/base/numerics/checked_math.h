// Chromium's CheckedNumeric: integer arithmetic that remembers whether any step overflowed, or
// divided by zero, rather than wrapping.
#pragma once
#include <base/logging.h>
#include <base/numerics/safe_conversions.h>
#include <concepts>
#include <type_traits>

namespace base {
template <typename T> class CheckedNumeric;

namespace internal {
template <typename T> struct Unchecked {
  using type = T;
};
template <typename T> struct Unchecked<CheckedNumeric<T>> {
  using type = T;
};

template <typename T> constexpr auto valueOf(const T &value) {
  if constexpr (requires { value.valid_; }) {
    return value.value_;
  } else {
    return value;
  }
}
template <typename T> constexpr bool validOf(const T &value) {
  if constexpr (requires { value.valid_; }) {
    return value.valid_;
  } else {
    return true;
  }
}
} // namespace internal

template <typename T> class CheckedNumeric {
  static_assert(std::integral<T>);

public:
  using type = T;

  constexpr CheckedNumeric() = default;
  template <typename U>
    requires std::integral<U> || std::is_enum_v<U>
  constexpr CheckedNumeric(U value)
      : value_(static_cast<T>(value)), valid_(IsValueInRangeForNumericType<T>(value)) {}
  template <typename U>
  constexpr CheckedNumeric(const CheckedNumeric<U> &other)
      : value_(static_cast<T>(other.value_)),
        valid_(other.valid_ && IsValueInRangeForNumericType<T>(other.value_)) {}

  constexpr bool IsValid() const { return valid_; }
  template <typename U = T> constexpr bool AssignIfValid(U *out) const {
    if (!valid_ || !IsValueInRangeForNumericType<U>(value_)) {
      return false;
    }
    *out = static_cast<U>(value_);
    return true;
  }
  template <typename U = T> constexpr U ValueOrDie() const {
    CHECK(valid_ && IsValueInRangeForNumericType<U>(value_));
    return static_cast<U>(value_);
  }
  template <typename U = T, typename D> constexpr U ValueOrDefault(D otherwise) const {
    if (!valid_ || !IsValueInRangeForNumericType<U>(value_)) {
      return static_cast<U>(otherwise);
    }
    return static_cast<U>(value_);
  }
  template <typename U> constexpr CheckedNumeric<U> Cast() const {
    return CheckedNumeric<U>(*this);
  }

  constexpr CheckedNumeric Abs() const {
    if (value_ < 0) {
      return CheckedNumeric() - *this;
    }
    return *this;
  }
  constexpr CheckedNumeric operator-() const { return CheckedNumeric(0) - *this; }

#define CHECKED_ASSIGNMENT(op)                                                                     \
  template <typename U> constexpr CheckedNumeric &operator op## = (const U &other) {               \
    return *this = *this op other;                                                                 \
  }
  CHECKED_ASSIGNMENT(+)
  CHECKED_ASSIGNMENT(-)
  CHECKED_ASSIGNMENT(*)
  CHECKED_ASSIGNMENT(/)
  CHECKED_ASSIGNMENT(%)
  CHECKED_ASSIGNMENT(<<)
  CHECKED_ASSIGNMENT(>>)
  CHECKED_ASSIGNMENT(&)
  CHECKED_ASSIGNMENT(|)
#undef CHECKED_ASSIGNMENT
  constexpr CheckedNumeric &operator++() { return *this += 1; }
  constexpr CheckedNumeric &operator--() { return *this -= 1; }

  T value_ = 0;
  bool valid_ = true;
};

namespace internal {
// Which type a binary operation on two operands, one at least checked, gives: as Chromium does,
// the larger of the two, signed if either is.
template <typename L, typename R>
using Result =
    std::conditional_t<(sizeof(typename Unchecked<L>::type) >= sizeof(typename Unchecked<R>::type)),
                       std::conditional_t<std::is_signed_v<typename Unchecked<R>::type>,
                                          std::make_signed_t<typename Unchecked<L>::type>,
                                          typename Unchecked<L>::type>,
                       std::conditional_t<std::is_signed_v<typename Unchecked<L>::type>,
                                          std::make_signed_t<typename Unchecked<R>::type>,
                                          typename Unchecked<R>::type>>;

template <typename T>
concept Operand = std::integral<T> || requires { typename T::type; };

template <typename L, typename R, typename Do>
constexpr CheckedNumeric<Result<L, R>> apply(const L &left, const R &right, Do operation) {
  CheckedNumeric<Result<L, R>> result;
  auto valid =
      validOf(left) && validOf(right) && operation(valueOf(left), valueOf(right), result.value_);
  result.valid_ = valid;
  if (!valid) {
    result.value_ = 0;
  }
  return result;
}
} // namespace internal

template <typename L, typename R>
  requires(internal::Operand<L> && internal::Operand<R> &&
           (requires(L l) { l.valid_; } || requires(R r) { r.valid_; }))
constexpr auto operator+(const L &left, const R &right) {
  return internal::apply(
      left, right, [](auto l, auto r, auto &out) { return !__builtin_add_overflow(l, r, &out); });
}
template <typename L, typename R>
  requires(internal::Operand<L> && internal::Operand<R> &&
           (requires(L l) { l.valid_; } || requires(R r) { r.valid_; }))
constexpr auto operator-(const L &left, const R &right) {
  return internal::apply(
      left, right, [](auto l, auto r, auto &out) { return !__builtin_sub_overflow(l, r, &out); });
}
template <typename L, typename R>
  requires(internal::Operand<L> && internal::Operand<R> &&
           (requires(L l) { l.valid_; } || requires(R r) { r.valid_; }))
constexpr auto operator*(const L &left, const R &right) {
  return internal::apply(
      left, right, [](auto l, auto r, auto &out) { return !__builtin_mul_overflow(l, r, &out); });
}
template <typename L, typename R>
  requires(internal::Operand<L> && internal::Operand<R> &&
           (requires(L l) { l.valid_; } || requires(R r) { r.valid_; }))
constexpr auto operator/(const L &left, const R &right) {
  return internal::apply(left, right, [](auto l, auto r, auto &out) {
    using Out = std::remove_reference_t<decltype(out)>;
    if (r == 0 || !std::in_range<Out>(l) || !std::in_range<Out>(r)) {
      return false;
    }
    if constexpr (std::is_signed_v<Out>) {
      if (static_cast<Out>(l) == std::numeric_limits<Out>::lowest() && static_cast<Out>(r) == -1) {
        return false;
      }
    }
    out = static_cast<Out>(l) / static_cast<Out>(r);
    return true;
  });
}
template <typename L, typename R>
  requires(internal::Operand<L> && internal::Operand<R> &&
           (requires(L l) { l.valid_; } || requires(R r) { r.valid_; }))
constexpr auto operator%(const L &left, const R &right) {
  return internal::apply(left, right, [](auto l, auto r, auto &out) {
    using Out = std::remove_reference_t<decltype(out)>;
    if (r == 0 || !std::in_range<Out>(l) || !std::in_range<Out>(r)) {
      return false;
    }
    if constexpr (std::is_signed_v<Out>) {
      if (static_cast<Out>(r) == -1) {
        out = 0;
        return true;
      }
    }
    out = static_cast<Out>(l) % static_cast<Out>(r);
    return true;
  });
}
template <typename L, typename R>
  requires(internal::Operand<L> && internal::Operand<R> && requires(L l) { l.valid_; })
constexpr auto operator<<(const L &left, const R &right) {
  return internal::apply(left, right, [](auto l, auto r, auto &out) {
    using Out = std::remove_reference_t<decltype(out)>;
    if (r < 0 || r >= static_cast<decltype(r)>(sizeof(Out) * 8) || l < 0) {
      return false;
    }
    return !__builtin_mul_overflow(l, static_cast<Out>(1) << r, &out);
  });
}
template <typename L, typename R>
  requires(internal::Operand<L> && internal::Operand<R> && requires(L l) { l.valid_; })
constexpr auto operator>>(const L &left, const R &right) {
  return internal::apply(left, right, [](auto l, auto r, auto &out) {
    using Out = std::remove_reference_t<decltype(out)>;
    if (r < 0 || r >= static_cast<decltype(r)>(sizeof(Out) * 8) || !std::in_range<Out>(l)) {
      return false;
    }
    out = static_cast<Out>(l >> r);
    return true;
  });
}
template <typename L, typename R>
  requires(internal::Operand<L> && internal::Operand<R> &&
           (requires(L l) { l.valid_; } || requires(R r) { r.valid_; }))
constexpr auto operator&(const L &left, const R &right) {
  return internal::apply(left, right, [](auto l, auto r, auto &out) {
    using Out = std::remove_reference_t<decltype(out)>;
    if (!std::in_range<Out>(l) || !std::in_range<Out>(r)) {
      return false;
    }
    out = static_cast<Out>(l) & static_cast<Out>(r);
    return true;
  });
}
template <typename L, typename R>
  requires(internal::Operand<L> && internal::Operand<R> &&
           (requires(L l) { l.valid_; } || requires(R r) { r.valid_; }))
constexpr auto operator|(const L &left, const R &right) {
  return internal::apply(left, right, [](auto l, auto r, auto &out) {
    using Out = std::remove_reference_t<decltype(out)>;
    if (!std::in_range<Out>(l) || !std::in_range<Out>(r)) {
      return false;
    }
    out = static_cast<Out>(l) | static_cast<Out>(r);
    return true;
  });
}

template <typename T> constexpr CheckedNumeric<T> MakeCheckedNum(T value) { return value; }

template <typename L, typename R> constexpr auto CheckAdd(L left, R right) {
  return CheckedNumeric<typename internal::Unchecked<L>::type>(left) + right;
}
template <typename L, typename R> constexpr auto CheckSub(L left, R right) {
  return CheckedNumeric<typename internal::Unchecked<L>::type>(left) - right;
}
template <typename L, typename R> constexpr auto CheckMul(L left, R right) {
  return CheckedNumeric<typename internal::Unchecked<L>::type>(left) * right;
}
template <typename L, typename R> constexpr auto CheckDiv(L left, R right) {
  return CheckedNumeric<typename internal::Unchecked<L>::type>(left) / right;
}
} // namespace base
