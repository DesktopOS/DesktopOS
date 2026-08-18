#pragma once

#include <mm/types.h>

#include <utility>

namespace desktop::kernel::mm {

class PageDb {
public:
  static physaddr_t allocate(size_t size, bool zeroed);
  static void free(physaddr_t address, size_t size);
  static std::pair<physaddr_t, physaddr_t> getRegion();
};

} // namespace desktop::kernel::mm