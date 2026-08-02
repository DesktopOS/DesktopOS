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
constinit std::array<Pte, 512> Identity3 Aligned(kPageSize) = [] {
  std::array<Pte, 512> table{};
  table[0] = Pte::largePage(0, MemoryPermissions::kReadExecute).global(true);
  table[510] = Pte::largePage(0, MemoryPermissions::kReadWriteExecute).global(true);
  return table;
}();

//
// The level 4 table cannot be built this way. Its entries hold the physical
// addresses of other tables, which are linker-resolved symbols, and
// reinterpret_cast is not allowed in a constant expression -- so boot.asm
// still fills it in. It is constinit so that it is guaranteed to reach .bss by
// static initialization: a dynamic initializer would run afterwards, from
// .init_array, and wipe what boot.asm wrote.
//
constinit Pte Initial4[512] Aligned(kPageSize) = {};
void *StartApCode = reinterpret_cast<void *>(0x8000);
ApStartupData *StartApData = reinterpret_cast<ApStartupData *>(0x9000);

//
// Fill in the level 3 table behind kDirectMapBase, one 1 GB page per entry,
// covering every byte up to the top of physical memory. boot.asm has already
// pointed level 4 entry 510 at this table, so the map goes live the moment the
// entries are written.
//
// The mappings are global, so they survive every address space switch, and
// no-execute, because nothing is ever run through the direct map -- the kernel
// image is separately mapped from its program headers with real permissions.
//
// Rounding up means the last entry can extend past the end of RAM into
// whatever the firmware put above it. That is why physicalAddressToVirtual is
// only ever called with an address the page database vouched for.
//
static void initializeDirectMap(physaddr_t topOfRange) {
  auto entries = (topOfRange + kLargePageSize - 1) / kLargePageSize;
  if (entries > std::size(DirectMap3)) {
    panic("Physical memory exceeds the direct map");
  }

  for (size_t i = 0; i < entries; ++i) {
    DirectMap3[i].update(
        Pte::largePage(i * kLargePageSize, MemoryPermissions::kReadWrite).global(true));
  }

  invalidateTlb();
}

void initializePageDatabase(physaddr_t highestAvailable, physaddr_t topOfRange) {
  if (!highestAvailable || !topOfRange || highestAvailable % kPageSize || topOfRange % kPageSize) {
    panic("The memory map provided by the boot loader is invalid");
  }

  //
  // Everything below depends on being able to reach physical memory by address,
  // so the direct map has to exist first.
  //
  initializeDirectMap(topOfRange);

  //
  // Calculate the size needed for the page database based on the highest available memory
  // address, and start the database at that distance from the top of the available range.
  //
  auto start = topOfRange - highestAvailable / kPageSize * sizeof(PageDatabaseEntry);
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
    auto type = PageDatabaseEntry::Type::kReserved;
    if ((entry->physicalAddress() >= start) && (entry->physicalAddress() < end)) {
      type = PageDatabaseEntry::Type::kInUse;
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
    reservePte(addPtr(address, i * kPageSize));
    mapPage(addPtr(address, i * kPageSize), physical + i * kPageSize, permissions);
  }
}

static void allocateTopLevelPageTable() {
  //
  // Allocate a new level 4 page table.
  //
  Pte level4 = Pte(Pte::Type::kPhysical, virtualAddressToPhysical(KernelPageDirectory),
                   MemoryPermissions::kReadWriteExecute)
                   .global(true);

  //
  // Add the self-map and the direct map to the new page table. Reaching it is
  // a plain addition now that the direct map covers all of physical memory.
  //
  auto level4pte = static_cast<Pte *>(physicalAddressToVirtual(level4.physicalAddress()));
  level4pte[256] = level4;
  level4pte[510] = Initial4[510];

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
  markPageRangeInUse(0, kPageSize);

  //
  // Reserve two pages below 1 MB to use for AP startup. These addresses must match those used in
  // startup.S.
  //
  markPageRangeInUse(reinterpret_cast<physaddr_t>(StartApCode), 2 * kPageSize);

  for (auto entry = pageDatabase; entry != pageDatabaseEnd; ++entry) {
    if (entry->type() == PageDatabaseEntry::Type::kFree) {
      freePageList.push_front(*entry);
    }
  }

  DbgPrintf("Free memory: %zu MB", freePageList.size() * kPageSize / 0x100000);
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
        permissions = MemoryPermissions::kReadWrite;
      } else if ((phdr->p_flags & (PF_W | PF_X)) == PF_X) {
        permissions = MemoryPermissions::kReadExecute;
      } else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == PF_R) {
        permissions = MemoryPermissions::kRead;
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
  // The page database needs no mapping of its own. It lives in the direct map,
  // which the new page table inherits along with the self-map above, and which
  // is global so the switch below does not disturb it.
  //

  //
  // Map the framebuffer.
  //
  reservePte(reinterpret_cast<void *>(0xffffffff800b8000));
  mapPage(reinterpret_cast<void *>(0xffffffff800b8000), 0xb8000, MemoryPermissions::kReadWrite);

  //
  // Start using the newly-constructed page tables.
  //
  switchPageTables(Initial4[256].physicalAddress());

  //
  // Identity map the AP startup pages.
  //
  mapPageRange(StartApCode, reinterpret_cast<physaddr_t>(StartApCode), 2 * kPageSize,
               MemoryPermissions::kReadWrite);
}

void markPageRangeFree(physaddr_t address, size_t size) {
  //
  // Do not mark partial pages as available, in case part of the page is reserved for some other
  // use.
  //
  if (size < kPageSize) {
    return;
  }

  auto start = alignUp(address, kPageSize);
  auto end = alignDown(address + size, kPageSize);

  DbgPrintf("Marking %llx-%llx free", start, end);

  for (auto i = start; i < end; i += kPageSize) {
    auto entry = getPageEntry(i);

    //
    // The page must exist in the memory map.
    //
    if (!entry) {
      panic("The memory map provided by the boot loader is invalid");
    } else if (entry->type() == PageDatabaseEntry::Type::kInUse) {
      //
      // The page may have already been marked as in-use.
      //
      continue;
    }

    entry->type(PageDatabaseEntry::Type::kFree);
  }
}

void markPageRangeInUse(physaddr_t address, size_t size) {
  //
  // Ensure that the entirety of the pages involved are marked, even if the specified range
  // contains partial pages.
  //
  auto pages = pagesInSpan(address, size);
  address = pageAlign(address);

  DbgPrintf("Marking %llx-%llx in-use", address, address + pages * kPageSize);

  for (auto i = address; i < address + pages * kPageSize; i += kPageSize) {
    auto entry = getPageEntry(i);

    //
    // The page must exist in the memory map and not have already been marked in-use.
    //
    if (!entry || (entry->type() != PageDatabaseEntry::Type::kFree)) {
      panic("The memory map provided by the boot loader is invalid");
    }

    entry->type(PageDatabaseEntry::Type::kInUse);
  }
}

} // namespace desktop::kernel::boot
