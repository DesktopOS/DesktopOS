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
    : m_ipr(Irql::kDispatch) {
  Pte *pte;

  //
  // During early boot, there is no PCB.
  //
  if (processorCount() == 0) {
    pte = getPte(reinterpret_cast<void *>(kHyperspaceBase), 1);
  } else {
    ProcessorControlBlock *pcb = currentPcb();
    auto base = kHyperspaceBase + pcb->Number * kHyperspacePagesPerProc * kPageSize;

    //
    // If there are no flushed pages available, flush the TLB.
    //
    if (!pcb->HyperspaceFlushed) {
      if (!pcb->HyperspaceFree) {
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
    m_index = __builtin_ctzl(pcb->HyperspaceFlushed);
    pte = getPte(reinterpret_cast<void *>(base + m_index * kPageSize), 1);
    pcb->HyperspaceFlushed.fetch_xor(1L << m_index);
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
  auto base = kHyperspaceBase + (pcb->Number * kHyperspacePagesPerProc + m_index) * kPageSize;

  auto pte = getPte(reinterpret_cast<void *>(base), 1);
  assert(pte->present());

  pte->update(Pte(Pte::Type::kReserved));
  currentPcb()->HyperspaceFree.fetch_or(1L << m_index, std::memory_order_release);
}

void *HyperspaceMapping::address() {
  if (processorCount() == 0) {
    return reinterpret_cast<void *>(kHyperspaceBase);
  }

  return reinterpret_cast<void *>(
      kHyperspaceBase + (currentPcb()->Number * kHyperspacePagesPerProc + m_index) * kPageSize);
}
} // namespace desktop::kernel
