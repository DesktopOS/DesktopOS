/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory management interoperability and stubs
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <kernel/heap_lock.h>

extern "C" void MallocAbort() { desktop::kernel::panic("Kernel heap is corrupt"); }

// The heap lock dlmalloc takes, described in internal/heap_lock.h.
//
// Dispatch level, which is the level allocatePool already runs at. dlmalloc calls mmap to grow the
// heap, and that path takes the pool lock; a heap lock any higher would be raising from a high
// level to a lower one, which the interrupt protection level panics on rather than allows. Dispatch
// is also enough for what the level is here to do -- the deferred procedure call queue and the
// scheduler are both masked by it, and both allocate, so it is what stops this processor from being
// interrupted into the heap while it is already inside it.
extern "C" int heapLockAcquire(HeapLock *lock) {
  auto previous = desktop::kernel::InterruptProtection::raise(desktop::kernel::Irql::kDispatch);

  uintptr_t uncontended = 0;
  while (!__atomic_compare_exchange_n(&lock->value, &uncontended, 1, true, __ATOMIC_ACQUIRE,
                                      __ATOMIC_RELAXED)) {
    uncontended = 0;
    desktop::kernel::cpuRelax();
  }

  lock->previousIrql = static_cast<uint64_t>(previous);
  return 0;
}

extern "C" int heapLockTry(HeapLock *lock) {
  auto previous = desktop::kernel::InterruptProtection::raise(desktop::kernel::Irql::kDispatch);

  uintptr_t uncontended = 0;
  if (!__atomic_compare_exchange_n(&lock->value, &uncontended, 1, false, __ATOMIC_ACQUIRE,
                                   __ATOMIC_RELAXED)) {
    desktop::kernel::InterruptProtection::lower(previous);
    return 0;
  }

  lock->previousIrql = static_cast<uint64_t>(previous);
  return 1;
}

extern "C" void heapLockRelease(HeapLock *lock) {
  // Read before the lock is given up. After the store it belongs to the next holder.
  auto previous = static_cast<desktop::kernel::Irql>(lock->previousIrql);

  __atomic_store_n(&lock->value, 0, __ATOMIC_RELEASE);
  desktop::kernel::InterruptProtection::lower(previous);
}

extern "C" const char unsigned *__map_file(const char *pathname, size_t *size) { return nullptr; }

// noexcept matches the declarations in common-include/libc/sys/mman.h. It has
// to go on the __-prefixed definitions rather than the aliases, because
// WeakAlias derives the alias's type with __typeof of this one. The try/catch
// below is unaffected: it handles the exception here rather than letting one
// escape.
extern "C" void *__mmap(void *addr, size_t len, int prot, int flags, int fildes,
                        off_t off) noexcept {
  if (addr || !len || (len % 0x1000) || (prot == PROT_NONE) || (prot & ~(PROT_READ | PROT_WRITE)) ||
      (flags & ~(MAP_PRIVATE | MAP_ANONYMOUS)) || (fildes != -1) || off) {
    assert(false);
    return MAP_FAILED;
  }

  desktop::MemoryPermissions permissions = desktop::MemoryPermissions::kRead;
  if (prot & PROT_WRITE) {
    permissions = desktop::MemoryPermissions::kReadWrite;
  }

  try {
    return desktop::kernel::allocatePool(len, permissions);
  } catch (desktop::OutOfMemoryException &e) {
    return MAP_FAILED;
  }
}
WeakAlias(__mmap, mmap);

// The length is ignored. The pool recorded how large the reservation was when it made it, and what
// dlmalloc thinks it asked for is the one number that could disagree.
extern "C" int __munmap(void *addr, size_t len) noexcept {
  desktop::kernel::freePool(addr);
  return 0;
}
WeakAlias(__munmap, munmap);
