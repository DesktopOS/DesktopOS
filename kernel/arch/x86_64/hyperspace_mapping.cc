/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Hyperspace mapping
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace desktop::kernel {

HyperspaceMapping::HyperspaceMapping(physaddr_t address, MemoryPermissions permissions)
    : ipr_(Irql::kDispatch) {
  Pte *pte;

  //
  // During early boot, there is no PCB.
  //
  if (processorCount() == 0) {
    pte = getPte(reinterpret_cast<void *>(kHyperspaceBase), 1);
  } else {
    ProcessorControlBlock *pcb = currentPcb();
    auto base = kHyperspaceBase + pcb->number * kHyperspacePagesPerProc * kPageSize;

    //
    // If there are no flushed pages available, flush the TLB.
    //
    if (!pcb->hyperspaceFlushed) {
      if (!pcb->hyperspaceFree) {
        throw OutOfMemoryException();
      }

      //
      // TLB flush-entire sets the hyperspace flushed bitmap to match the free bitmap.
      //
      invalidateLocalTlb();
    }

    //
    // Get a PTE for the first page that has already been flushed.
    //
    index_ = __builtin_ctzl(pcb->hyperspaceFlushed);
    pte = getPte(reinterpret_cast<void *>(base + index_ * kPageSize), 1);
    pcb->hyperspaceFlushed.fetch_xor(1L << index_);
  }

  assert(!pte->present());

  pte->update(Pte(Pte::Type::kPhysical, address, permissions));
}

HyperspaceMapping::~HyperspaceMapping() {
  if (processorCount() == 0) {
    auto pte = getPte(reinterpret_cast<void *>(kHyperspaceBase), 1);
    assert(pte->present());
    pte->update(Pte(Pte::Type::kInvalid));
    invalidateTlb(reinterpret_cast<void *>(kHyperspaceBase));
    return;
  }

  ProcessorControlBlock *pcb = currentPcb();
  auto base = kHyperspaceBase + (pcb->number * kHyperspacePagesPerProc + index_) * kPageSize;

  auto pte = getPte(reinterpret_cast<void *>(base), 1);
  assert(pte->present());

  pte->update(Pte(Pte::Type::kReserved));
  currentPcb()->hyperspaceFree.fetch_or(1L << index_, std::memory_order_release);
}

void *HyperspaceMapping::address() {
  if (processorCount() == 0) {
    return reinterpret_cast<void *>(kHyperspaceBase);
  }

  return reinterpret_cast<void *>(
      kHyperspaceBase + (currentPcb()->number * kHyperspacePagesPerProc + index_) * kPageSize);
}
} // namespace desktop::kernel
