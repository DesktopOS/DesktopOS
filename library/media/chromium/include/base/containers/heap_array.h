// Chromium's HeapArray: an array of a size fixed when it is made, on the heap.
#pragma once
#include <base/containers/span.h>
#include <memory>

namespace base {
template <typename T> class HeapArray {
public:
  HeapArray() = default;
  HeapArray(HeapArray &&) noexcept = default;
  HeapArray &operator=(HeapArray &&) noexcept = default;

  static HeapArray WithSize(size_t size) { return HeapArray(std::make_unique<T[]>(size), size); }
  static HeapArray Uninit(size_t size) {
    return HeapArray(std::make_unique_for_overwrite<T[]>(size), size);
  }
  static HeapArray CopiedFrom(span<const T> from) {
    auto array = Uninit(from.size());
    array.as_span().copy_from(from);
    return array;
  }

  T *data() const { return data_.get(); }
  size_t size() const { return size_; }
  bool empty() const { return size_ == 0; }
  T *begin() const { return data(); }
  T *end() const { return data() + size_; }
  T &operator[](size_t index) const {
    CHECK(index < size_);
    return data_[index];
  }
  span<T> as_span() const { return span<T>(data(), size_); }
  operator span<T>() const { return as_span(); }
  operator span<const T>() const { return as_span(); }
  span<T> first(size_t count) const { return as_span().first(count); }
  span<T> subspan(size_t offset, size_t count = dynamic_extent) const {
    return as_span().subspan(offset, count);
  }
  void copy_from(span<const T> from) const { as_span().copy_from(from); }
  void copy_prefix_from(span<const T> from) const { as_span().copy_prefix_from(from); }

private:
  HeapArray(std::unique_ptr<T[]> data, size_t size) : data_(std::move(data)), size_(size) {}
  std::unique_ptr<T[]> data_;
  size_t size_ = 0;
};
} // namespace base
