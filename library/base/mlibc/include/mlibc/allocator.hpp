#ifndef MLIBC_FRIGG_ALLOC
#define MLIBC_FRIGG_ALLOC

#include <frg/manual_box.hpp>
#include <frg/mutex.hpp>
#include <mlibc/lock.hpp>
#include <stddef.h>

struct MemoryAllocator {
  void *allocate(size_t size);
  void *allocate_aligned(size_t size, size_t alignment);
  void *allocate_zeroed(size_t count, size_t size);
  void free(void *ptr);
  void deallocate(void *ptr, size_t size);
  void *reallocate(void *ptr, size_t size);
  size_t get_size(void *ptr);
};

MemoryAllocator &getAllocator();

namespace mlibc {

void allocatorThreadInit();
void allocatorThreadDone();

template <typename T> struct lazy_eternal {
  constexpr lazy_eternal() = default;

  template <typename Self> auto &get(this Self &self) {
    if (__atomic_load_n(&self.initialized_, __ATOMIC_ACQUIRE)) {
      return *self.box_.get();
    }

    {
      frg::unique_lock lock{self.lock_};
      if (!__atomic_load_n(&self.initialized_, __ATOMIC_RELAXED)) {
        self.box_.initialize();
        __atomic_store_n(&self.initialized_, 1, __ATOMIC_RELEASE);
      }
    }

    return *self.box_.get();
  }

private:
  mutable uint32_t initialized_ = 0;
  mutable FutexLock lock_;
  mutable frg::manual_box<T> box_;
};

} // namespace mlibc

#endif
