#include <common/kprintf.h>
#include <mm/pool.h>
#include <string.h>

#include <array>

namespace desktop::kernel::mm {
namespace {

uint8_t bitmap_[0x10000];

class PoolAllocator {
public:
  // Try to allocate `num_pages` contiguous pages
  static void *allocate(size_t numPages) {
    if (numPages == 0 || numPages > kTotalPages) {
      return 0;
    }

    size_t max_start = kTotalPages - numPages + 1;
    for (size_t i = 0; i < max_start; ++i) {
      if (is_free(i, numPages)) {
        mark_allocated(i, numPages);
        return reinterpret_cast<void *>(kPoolBase + i * kPageSize);
      }
    }
    return nullptr; // not enough contiguous space
  }

  // Free previously allocated pages
  static void free(size_t start_page, size_t num_pages) {
    for (size_t i = 0; i < num_pages; ++i) {
      clear_bit(start_page + i);
    }
  }

  static bool is_allocated(size_t page_index) { return get_bit(page_index); }

private:
  static constexpr size_t kTotalPages = 0x80000;
  static constexpr uintptr_t kPoolBase = 0xffffff0000000000;

  static bool get_bit(size_t index) { return bitmap_[index / 8] & (1 << (index % 8)); }

  static void set_bit(size_t index) { bitmap_[index / 8] |= (1 << (index % 8)); }

  static void clear_bit(size_t index) { bitmap_[index / 8] &= ~(1 << (index % 8)); }

  static bool is_free(size_t start, size_t count) {
    for (size_t i = 0; i < count; ++i) {
      if (get_bit(start + i))
        return false;
    }
    return true;
  }

  static void mark_allocated(size_t start, size_t count) {
    for (size_t i = 0; i < count; ++i) {
      set_bit(start + i);
    }
  }
};

void *reserveMapping(size_t size) {
  size = alignUp(size, kPageSize);
  void *region = PoolAllocator::allocate(size / kPageSize);

  if (region == nullptr) {
    return nullptr;
  }

  for (size_t offset = 0; offset < size; offset += kPageSize) {
    reservePte(addPtr(region, offset));
  }

  return region;
}

} // namespace

void *mapIoSpace(physaddr_t physical, size_t size, Permission perm, Cache cache) {
  size = pagesInSpan(physical, size) * kPageSize;
  const auto offset = pageOffset(physical);
  physical = pageAlign(physical);

  void *address = reserveMapping(size);
  for (size_t i = 0; i < size; i += kPageSize) {
    mapPage(addPtr(address, i), physical + i, perm, cache);
  }

  kprintf("Mapped 0x%zx bytes of mmio space at phys 0x%llx to va %p", size, physical,
          addPtr(address, offset));

  return addPtr(address, offset);
}

} // namespace desktop::kernel::mm