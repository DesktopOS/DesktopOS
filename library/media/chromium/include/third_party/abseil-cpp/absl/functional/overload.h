// Abseil's Overload: a function object with each given one's overloads, for std::visit.
#pragma once

namespace absl {
template <typename... F> struct Overload : F... {
  using F::operator()...;
};
template <typename... F> Overload(F...) -> Overload<F...>;
} // namespace absl
