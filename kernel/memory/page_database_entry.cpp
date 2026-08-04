/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   PageDatabaseEntry class
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace desktop::kernel {

PageDatabaseEntry::PageDatabaseEntry(enum Type type, Pte *mappingPte) {
  assert((reinterpret_cast<uintptr_t>(mappingPte) & 3) == 0);
  mappingPte_ = mappingPte;
  type_ = type;
}

Pte *PageDatabaseEntry::mappingPte() {
  return reinterpret_cast<Pte *>(reinterpret_cast<uintptr_t>(mappingPte_) & ~3UL);
}

physaddr_t PageDatabaseEntry::physicalAddress() { return (this - pageDatabase) * kPageSize; }

enum PageDatabaseEntry::Type PageDatabaseEntry::type() { return type_; }

void PageDatabaseEntry::type(enum Type type) { type_ = type; }
} // namespace desktop::kernel
