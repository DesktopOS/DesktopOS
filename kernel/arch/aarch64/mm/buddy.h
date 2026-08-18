#pragma once

#include <mm/types.h>
#include <stddef.h>

namespace desktop::kernel::mm {

class BuddyAllocator {
public:
  static size_t init(size_t size, void *highestVa);
  static physaddr_t allocate(size_t size);
  static void deallocate(physaddr_t address, size_t size);
};

} // namespace desktop::kernel::mm