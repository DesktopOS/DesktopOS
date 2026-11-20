// Chromium's reference counted objects: RefCounted, RefCountedThreadSafe, and MakeRefCounted.
#pragma once
#include <atomic>
#include <base/memory/scoped_refptr.h>
#include <cstdint>

// Says a type's objects begin with a count of one, which Chromium checks; here they all begin at
// zero, and scoped_refptr takes the first reference.
#define REQUIRE_ADOPTION_FOR_REFCOUNTED_TYPE()

namespace base {
template <typename T> struct DefaultRefCountedTraits;
template <typename T> struct DefaultRefCountedThreadSafeTraits;

template <typename T, typename Traits = DefaultRefCountedTraits<T>> class RefCounted {
public:
  RefCounted(const RefCounted &) = delete;
  RefCounted &operator=(const RefCounted &) = delete;
  void AddRef() const { ++count_; }
  void Release() const {
    if (--count_ == 0) {
      Traits::Destruct(static_cast<const T *>(this));
    }
  }
  bool HasOneRef() const { return count_ == 1; }
  bool HasAtLeastOneRef() const { return count_ >= 1; }

protected:
  RefCounted() = default;
  ~RefCounted() = default;

private:
  // Deletes through this class, which the counted classes make a friend to reach their destructors.
  friend struct DefaultRefCountedTraits<T>;
  static void DeleteInternal(const T *object) { delete object; }

  mutable uint32_t count_ = 0;
};

template <typename T, typename Traits = DefaultRefCountedThreadSafeTraits<T>>
class RefCountedThreadSafe {
public:
  RefCountedThreadSafe(const RefCountedThreadSafe &) = delete;
  RefCountedThreadSafe &operator=(const RefCountedThreadSafe &) = delete;
  void AddRef() const { count_.fetch_add(1, std::memory_order_relaxed); }
  void Release() const {
    if (count_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      Traits::Destruct(static_cast<const T *>(this));
    }
  }
  bool HasOneRef() const { return count_.load(std::memory_order_acquire) == 1; }
  bool HasAtLeastOneRef() const { return count_.load(std::memory_order_acquire) >= 1; }

protected:
  RefCountedThreadSafe() = default;
  ~RefCountedThreadSafe() = default;

private:
  friend struct DefaultRefCountedThreadSafeTraits<T>;
  static void DeleteInternal(const T *object) { delete object; }

  mutable std::atomic<uint32_t> count_{0};
};

template <typename T> struct DefaultRefCountedTraits {
  static void Destruct(const T *object) { RefCounted<T>::DeleteInternal(object); }
};
template <typename T> struct DefaultRefCountedThreadSafeTraits {
  static void Destruct(const T *object) { RefCountedThreadSafe<T>::DeleteInternal(object); }
};

// A counted value.
template <typename T> class RefCountedData : public RefCountedThreadSafe<RefCountedData<T>> {
public:
  RefCountedData() = default;
  explicit RefCountedData(const T &value) : data(value) {}
  explicit RefCountedData(T &&value) : data(std::move(value)) {}
  T data;

private:
  friend class RefCountedThreadSafe<RefCountedData<T>>;
  ~RefCountedData() = default;
};

template <typename T, typename... Arguments>
scoped_refptr<T> MakeRefCounted(Arguments &&...arguments) {
  return scoped_refptr<T>(new T(std::forward<Arguments>(arguments)...));
}
} // namespace base
