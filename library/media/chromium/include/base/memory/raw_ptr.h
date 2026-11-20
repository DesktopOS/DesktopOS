// Chromium's raw_ptr, which checks for pointers left dangling in Chromium, as a plain pointer.
#pragma once
#include <base/compiler_specific.h>
#include <cstddef>
#include <type_traits>
#include <utility>

namespace base {
// Flags, combined with |, that Chromium's checks of raw_ptr read; nothing reads them here.
using RawPtrTraits = unsigned;
inline constexpr RawPtrTraits kEmpty = 0;
inline constexpr RawPtrTraits kMayDangle = 1;
inline constexpr RawPtrTraits kDisableHooks = 2;
inline constexpr RawPtrTraits kAllowPtrArithmetic = 4;

template <typename T, RawPtrTraits = kEmpty> class raw_ptr {
public:
  constexpr raw_ptr() = default;
  constexpr raw_ptr(std::nullptr_t) {}
  constexpr raw_ptr(T *pointer) : pointer_(pointer) {}
  template <typename U, RawPtrTraits Other>
  constexpr raw_ptr(const raw_ptr<U, Other> &other) : pointer_(other.get()) {}
  constexpr raw_ptr &operator=(T *pointer) {
    pointer_ = pointer;
    return *this;
  }
  constexpr T *get() const { return pointer_; }
  constexpr operator T *() const { return pointer_; }
  constexpr T *operator->() const { return pointer_; }
  template <typename U = T>
    requires(!std::is_void_v<U>)
  constexpr U &operator*() const {
    return *pointer_;
  }
  constexpr explicit operator bool() const { return pointer_ != nullptr; }
  // Arithmetic, which Chromium allows of pointers marked kAllowPtrArithmetic.
  constexpr raw_ptr &operator++() {
    ++pointer_;
    return *this;
  }
  constexpr raw_ptr &operator--() {
    --pointer_;
    return *this;
  }
  constexpr raw_ptr operator++(int) { return raw_ptr(pointer_++); }
  constexpr raw_ptr &operator+=(ptrdiff_t delta) {
    pointer_ += delta;
    return *this;
  }
  constexpr raw_ptr &operator-=(ptrdiff_t delta) {
    pointer_ -= delta;
    return *this;
  }
  T *ExtractAsDangling() { return std::exchange(pointer_, nullptr); }

private:
  T *pointer_ = nullptr;
};

} // namespace base

using base::raw_ptr;
inline constexpr base::RawPtrTraits DisableDanglingPtrDetection = base::kMayDangle;
inline constexpr base::RawPtrTraits DanglingUntriaged = base::kMayDangle;
inline constexpr base::RawPtrTraits AllowPtrArithmetic = base::kAllowPtrArithmetic;
