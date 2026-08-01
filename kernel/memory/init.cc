/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory management initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace desktop::kernel::boot {

//
// The level 3 table boot runs on, built at compile time because both of its
// entries are literals. Entry 0 identity maps the first LargePageSize bytes so
// the 32-bit code keeps executing after paging comes on; entry 510 maps the
// same physical memory again at kernel_mapping_addr, which is what start64
// jumps through. Everything is global, because these mappings outlive every
// address space switch.
//
// Read-execute for the identity mapping and read-write-execute for the kernel
// one matches what boot.asm set when it built this table by hand: P|PS|G and
// P|PS|RW|G respectively. Neither sets NX, because the kernel image is in here.
//
// std::array rather than a plain array only because C++ has no array
// designated initializers and this table is sparse. The mangled symbol name is
// unchanged either way -- variable manglings do not encode the type -- so
// boot.asm still resolves it, and nothing in C++ indexes this table.
constinit std::array<Pte, 512> Identity3 Aligned(PageSize) = [] {
  std::array<Pte, 512> table{};
  table[0] = Pte::largePage(0, MemoryPermissions::ReadExecute).global(true);
  table[510] = Pte::largePage(0, MemoryPermissions::ReadWriteExecute).global(true);
  return table;
}();

//
// The remaining boot tables cannot be built this way. Every one of their
// entries holds the physical address of another table, which is a linker
// resolved symbol, and reinterpret_cast is not allowed in a constant
// expression -- so boot.asm still fills these three in. They are constinit so
// that they are guaranteed to reach .bss by static initialization: a dynamic
// initializer would run after boot.asm had already filled them.
//
constinit Pte Initial4[512] Aligned(PageSize) = {};
void *StartApCode = reinterpret_cast<void *>(0x8000);
ApStartupData *StartApData = reinterpret_cast<ApStartupData *>(0x9000);

void initializeHyperspace(ProcessorControlBlock *pcb) {
  for (int i = 0; i < HyperspacePagesPerProc; ++i) {
    reservePte(reinterpret_cast<void *>(HyperspaceBase +
                                        (pcb->Number * HyperspacePagesPerProc + i) * PageSize));
  }
}

void initializePageDatabase(physaddr_t highestAvailable, physaddr_t topOfRange) {
  if (!highestAvailable || !topOfRange || highestAvailable % PageSize || topOfRange % PageSize) {
    panic("The memory map provided by the boot loader is invalid");
  }

  //
  // The page database ends at the end of the supplied memory region or 1 GB, whichever is first.
  // At this stage of boot, the first 1 GB of RAM is identity-mapped.
  //
  topOfRange = std::min(topOfRange, 0x40000000UL);

  //
  // Calculate the size needed for the page database based on the highest available memory
  // address, and start the database at that distance from the top of the available range.
  //
  auto start = topOfRange - highestAvailable / PageSize * sizeof(PageDatabaseEntry);
  pageDatabase = reinterpret_cast<PageDatabaseEntry *>(physicalAddressToVirtual(start));

  //
  // pageDatabaseEnd is one byte beyond the last entry.
  //
  auto end = topOfRange;
  pageDatabaseEnd = reinterpret_cast<PageDatabaseEntry *>(physicalAddressToVirtual(end));

  //
  // Initialize each page as reserved, except for the page database pages, which are in use. Some
  // of the reserved pages will be converted to other types later.
  //
  for (auto entry = pageDatabase; entry < pageDatabaseEnd; ++entry) {
    auto type = PageDatabaseEntry::Type::Reserved;
    if ((entry->physicalAddress() >= start) && (entry->physicalAddress() < end)) {
      type = PageDatabaseEntry::Type::InUse;
    }

    //
    // Initialize page database entry.
    //
    new (entry) PageDatabaseEntry(type, nullptr);
  }

  DbgPrintf("Page database %p-%p", pageDatabase, pageDatabaseEnd);
}

static void mapPageRange(void *address, physaddr_t physical, size_t size,
                         MemoryPermissions permissions) {
  auto pages = pagesInSpan(address, size);
  address = pageAlign(address);
  physical = pageAlign(physical);

  for (size_t i = 0; i < pages; ++i) {
    reservePte(addPtr(address, i * PageSize));
    mapPage(addPtr(address, i * PageSize), physical + i * PageSize, permissions);
  }
}

static void allocateTopLevelPageTable() {
  //
  // Allocate a new level 4 page table.
  //
  Pte level4 = Pte(Pte::Type::Physical, virtualAddressToPhysical(KernelPageDirectory),
                   MemoryPermissions::ReadWriteExecute)
                   .global(true);

  //
  // Add self-map and hyperspace entries to the new page table.
  //
  {
    HyperspaceMapping level4Mapping(level4.physicalAddress(), MemoryPermissions::ReadWrite);
    Pte *level4pte = reinterpret_cast<Pte *>(level4Mapping.address());
    level4pte[256] = level4;
    level4pte[510] = Initial4[510];
  }

  //
  // Switch current self-map to point to the new page table.
  //
  Initial4[256].update(level4);
  invalidateTlb();
}

void initializeMemory() {
  //
  // Mark the page at address 0 as in-use, so that 0 can be used as an invalid physical address.
  //
  markPageRangeInUse(0, PageSize);

  //
  // Reserve two pages below 1 MB to use for AP startup. These addresses must match those used in
  // startup.S.
  //
  markPageRangeInUse(reinterpret_cast<physaddr_t>(StartApCode), 2 * PageSize);

  for (auto entry = pageDatabase; entry != pageDatabaseEnd; ++entry) {
    if (entry->type() == PageDatabaseEntry::Type::Free) {
      freePageList.push_front(*entry);
    }
  }

  DbgPrintf("Free memory: %zu MB", freePageList.size() * PageSize / 0x100000);
  allocateTopLevelPageTable();

  //
  // Iterate through the kernel segments and map the ranges with small pages and appropriate
  // permissions.
  //
  for (ElfW(Half) i = 0; i < KernelExecutable.ehdr()->e_phnum; ++i) {
    auto phdr = KernelExecutable.phdr(i);
    if (phdr->p_type == PT_LOAD) {
      MemoryPermissions permissions;
      if ((phdr->p_flags & (PF_W | PF_X)) == PF_W) {
        permissions = MemoryPermissions::ReadWrite;
      } else if ((phdr->p_flags & (PF_W | PF_X)) == PF_X) {
        permissions = MemoryPermissions::ReadExecute;
      } else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == PF_R) {
        permissions = MemoryPermissions::Read;
      } else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == 0) {
        continue;
      } else {
        panic("The Desktop kernel is corrupt");
      }

      mapPageRange(reinterpret_cast<void *>(phdr->p_vaddr), phdr->p_paddr, phdr->p_memsz,
                   permissions);
    }
  }

  //
  // Map the page database.
  //
  mapPageRange(pageDatabase, virtualAddressToPhysical(pageDatabase),
               reinterpret_cast<uintptr_t>(pageDatabaseEnd) -
                   reinterpret_cast<uintptr_t>(pageDatabase),
               MemoryPermissions::ReadWrite);

  //
  // Map the framebuffer.
  //
  reservePte(reinterpret_cast<void *>(0xffffffff800b8000));
  mapPage(reinterpret_cast<void *>(0xffffffff800b8000), 0xb8000, MemoryPermissions::ReadWrite);

  //
  // Start using the newly-constructed page tables.
  //
  switchPageTables(Initial4[256].physicalAddress());

  //
  // Identity map the AP startup pages.
  //
  mapPageRange(StartApCode, reinterpret_cast<physaddr_t>(StartApCode), 2 * PageSize,
               MemoryPermissions::ReadWrite);
}

void markPageRangeFree(physaddr_t address, size_t size) {
  //
  // Do not mark partial pages as available, in case part of the page is reserved for some other
  // use.
  //
  if (size < PageSize) {
    return;
  }

  auto start = alignUp(address, PageSize);
  auto end = alignDown(address + size, PageSize);

  DbgPrintf("Marking %llx-%llx free", start, end);

  for (auto i = start; i < end; i += PageSize) {
    auto entry = getPageEntry(i);

    //
    // The page must exist in the memory map.
    //
    if (!entry) {
      panic("The memory map provided by the boot loader is invalid");
    } else if (entry->type() == PageDatabaseEntry::Type::InUse) {
      //
      // The page may have already been marked as in-use.
      //
      continue;
    }

    entry->type(PageDatabaseEntry::Type::Free);
  }
}

void markPageRangeInUse(physaddr_t address, size_t size) {
  //
  // Ensure that the entirety of the pages involved are marked, even if the specified range
  // contains partial pages.
  //
  auto pages = pagesInSpan(address, size);
  address = pageAlign(address);

  DbgPrintf("Marking %llx-%llx in-use", address, address + pages * PageSize);

  for (auto i = address; i < address + pages * PageSize; i += PageSize) {
    auto entry = getPageEntry(i);

    //
    // The page must exist in the memory map and not have already been marked in-use.
    //
    if (!entry || (entry->type() != PageDatabaseEntry::Type::Free)) {
      panic("The memory map provided by the boot loader is invalid");
    }

    entry->type(PageDatabaseEntry::Type::InUse);
  }
}

void *physicalAddressToVirtual(physaddr_t address) {
  //
  // Address must be within the first 1 GB of RAM.
  //
  assert(address < 0x40000000UL);
  return addPtr(&__kernel_mapping_start, address);
}
} // namespace desktop::kernel::boot
