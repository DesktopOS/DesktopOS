// Chromium's scoped_refptr: a counted reference to an object with AddRef() and Release().
#pragma once
#include <cstddef>
#include <utility>

template <typename T> class scoped_refptr {
public:
  using element_type = T;

  constexpr scoped_refptr() = default;
  constexpr scoped_refptr(std::nullptr_t) {}
  scoped_refptr(T *pointer) : pointer_(pointer) {
    if (pointer_) {
      pointer_->AddRef();
    }
  }
  scoped_refptr(const scoped_refptr &other) : scoped_refptr(other.pointer_) {}
  template <typename U> scoped_refptr(const scoped_refptr<U> &other) : scoped_refptr(other.get()) {}
  scoped_refptr(scoped_refptr &&other) noexcept
      : pointer_(std::exchange(other.pointer_, nullptr)) {}
  template <typename U>
  scoped_refptr(scoped_refptr<U> &&other) noexcept : pointer_(other.release()) {}
  ~scoped_refptr() {
    if (pointer_) {
      pointer_->Release();
    }
  }

  scoped_refptr &operator=(std::nullptr_t) {
    reset();
    return *this;
  }
  scoped_refptr &operator=(T *pointer) { return *this = scoped_refptr(pointer); }
  scoped_refptr &operator=(scoped_refptr other) noexcept {
    std::swap(pointer_, other.pointer_);
    return *this;
  }

  T *get() const { return pointer_; }
  T &operator*() const { return *pointer_; }
  T *operator->() const { return pointer_; }
  explicit operator bool() const { return pointer_ != nullptr; }
  void reset() { scoped_refptr().swap(*this); }
  void swap(scoped_refptr &other) noexcept { std::swap(pointer_, other.pointer_); }
  // Gives up the reference without releasing it.
  [[nodiscard]] T *release() { return std::exchange(pointer_, nullptr); }

  template <typename U> bool operator==(const scoped_refptr<U> &other) const {
    return pointer_ == other.get();
  }
  template <typename U> bool operator==(const U *other) const { return pointer_ == other; }
  bool operator==(std::nullptr_t) const { return pointer_ == nullptr; }
  template <typename U> auto operator<=>(const scoped_refptr<U> &other) const {
    return pointer_ <=> other.get();
  }

private:
  T *pointer_ = nullptr;
};

namespace base {
// A reference to an object whose count already holds one for it, as a new one's does.
template <typename T> scoped_refptr<T> AdoptRef(T *pointer) {
  scoped_refptr<T> adopted(pointer);
  pointer->Release();
  return adopted;
}

template <typename T> scoped_refptr<T> WrapRefCounted(T *pointer) {
  return scoped_refptr<T>(pointer);
}
} // namespace base
