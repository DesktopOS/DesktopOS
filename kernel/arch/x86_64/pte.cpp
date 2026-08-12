/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Pte class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/pte.h>
#include <atomic>
#include <kernel/memory.h>

namespace desktop::kernel {

// The rest of Pte is constexpr and therefore defined in private/memory.h. Only
// the store to a live entry is left here, because it is the one operation that
// is never a constant expression.
//
// The write goes through a volatile lvalue so the compiler cannot split, sink
// or elide it: a page table entry has to become visible to the walker as a
// single 64-bit store, never as two halves. The fence that follows keeps the
// entry from being reordered against the memory it describes -- on x86 the
// store ordering rules already give most of this, but stating it here is what
// makes the class correct on a weakly ordered architecture.
void Pte::update(Pte pte) {
  static_cast<volatile Pte *>(this)->mAsInt = pte.mAsInt;
  std::atomic_thread_fence(std::memory_order_seq_cst);
}
} // namespace desktop::kernel
