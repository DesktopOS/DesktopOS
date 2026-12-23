/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pte class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/pte.h>
#include <atomic>
#include <kernel/memory.h>

namespace desktop::kernel {

// The rest of Pte is constexpr and defined in arch/pte.h. Only the store to a live entry is here,
// since it is never a constant expression.
//
// The write goes through a volatile lvalue so the compiler cannot split, sink or elide it: the
// walker must see a single 64-bit store, never two halves. The fence keeps the entry from being
// reordered against the memory it describes; x86 ordering already provides most of this, but
// stating it keeps the class correct on weakly ordered architectures.
void Pte::update(Pte pte) {
  static_cast<volatile Pte *>(this)->mAsInt = pte.mAsInt;
  std::atomic_thread_fence(std::memory_order_seq_cst);
}

// Read first, since most entries a sweep passes were cleared by the last one, and a plain read is
// far cheaper than a locked operation.
bool Pte::takeAccessed() {
  constexpr uint64_t kAccessed = uint64_t{1} << 5;
  return (__atomic_load_n(&mAsInt, __ATOMIC_RELAXED) & kAccessed) &&
         (__atomic_fetch_and(&mAsInt, ~kAccessed, __ATOMIC_RELAXED) & kAccessed);
}

// A locked compare-exchange, which orders like update's store and fence.
bool Pte::install(Pte expected, Pte pte) {
  return __atomic_compare_exchange_n(&mAsInt, &expected.mAsInt, pte.mAsInt, false, __ATOMIC_SEQ_CST,
                                     __ATOMIC_SEQ_CST);
}
} // namespace desktop::kernel
