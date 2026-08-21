#include <errno.h>
#include <mlibc/allocator.hpp>
#include <stddef.h>

extern "C" {

void *memalign(size_t alignment, size_t size) {
  if (!alignment || (alignment & (alignment - 1))) {
    errno = EINVAL;
    return nullptr;
  }
  auto pointer = getAllocator().allocate_aligned(size, alignment);
  if (!pointer) {
    errno = ENOMEM;
  }
  return pointer;
}

size_t malloc_usable_size(void *pointer) { return pointer ? getAllocator().get_size(pointer) : 0; }
}
