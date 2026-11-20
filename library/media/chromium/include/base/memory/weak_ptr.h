// Chromium's weak pointers, which only code for protected content uses, which the system does not
// decode: a factory that gives none.
#pragma once

namespace base {
template <typename T> class WeakPtr {
public:
  T *get() const { return nullptr; }
  explicit operator bool() const { return false; }
};

template <typename T> class WeakPtrFactory {
public:
  explicit WeakPtrFactory(T *) {}
  WeakPtrFactory(const WeakPtrFactory &) = delete;
  WeakPtrFactory &operator=(const WeakPtrFactory &) = delete;
  WeakPtr<T> GetWeakPtr() const { return {}; }
  void InvalidateWeakPtrs() {}
};
} // namespace base
