/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory management interoperability and stubs
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

extern "C" void MallocAbort() { desktop::kernel::Panic("Kernel heap is corrupt"); }

extern "C" const char unsigned *__map_file(const char *pathname, size_t *size) { return nullptr; }

//
// noexcept matches the declarations in common-include/libc/sys/mman.h. It has
// to go on the __-prefixed definitions rather than the aliases, because
// WeakAlias derives the alias's type with __typeof of this one. The try/catch
// below is unaffected: it handles the exception here rather than letting one
// escape.
//
extern "C" void *__mmap(void *addr, size_t len, int prot, int flags, int fildes,
                        off_t off) noexcept {
  if (addr || !len || (len % 0x1000) || (prot == PROT_NONE) || (prot & ~(PROT_READ | PROT_WRITE)) ||
      (flags & ~(MAP_PRIVATE | MAP_ANONYMOUS)) || (fildes != -1) || off) {
    assert(false);
    return MAP_FAILED;
  }

  desktop::MemoryPermissions permissions = desktop::MemoryPermissions::Read;
  if (prot & PROT_WRITE) {
    permissions = desktop::MemoryPermissions::ReadWrite;
  }

  try {
    return desktop::kernel::AllocatePool(len, permissions);
  } catch (desktop::OutOfMemoryException &e) {
    return MAP_FAILED;
  }
}
WeakAlias(__mmap, mmap);

extern "C" int __munmap(void *addr, size_t len) noexcept {
  desktop::kernel::FreePool(addr, len);
  return 0;
}
WeakAlias(__munmap, munmap);
