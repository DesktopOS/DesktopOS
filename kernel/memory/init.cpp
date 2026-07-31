/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory management initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace Desktop::Kernel::Boot
{

    Pte Identity3[512] Aligned(PageSize);
    Pte Initial4[512] Aligned(PageSize);
    void *StartApCode = reinterpret_cast<void *>(0x8000);
    ApStartupData *StartApData = reinterpret_cast<ApStartupData *>(0x9000);

    void InitializeHyperspace(ProcessorControlBlock *pcb)
    {
        for (int i = 0; i < HyperspacePagesPerProc; ++i)
        {
            ReservePte(reinterpret_cast<void *>(
                HyperspaceBase + (pcb->Number * HyperspacePagesPerProc + i) * PageSize));
        }
    }

    void InitializePageDatabase(physaddr_t highestAvailable, physaddr_t topOfRange)
    {
        if (!highestAvailable || !topOfRange || highestAvailable % PageSize || topOfRange % PageSize)
        {
            Panic("The memory map provided by the boot loader is invalid");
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
        pageDatabase = reinterpret_cast<PageDatabaseEntry *>(PhysicalAddressToVirtual(start));

        //
        // pageDatabaseEnd is one byte beyond the last entry.
        //
        auto end = topOfRange;
        pageDatabaseEnd = reinterpret_cast<PageDatabaseEntry *>(PhysicalAddressToVirtual(end));

        //
        // Initialize each page as reserved, except for the page database pages, which are in use. Some
        // of the reserved pages will be converted to other types later.
        //
        for (auto entry = pageDatabase; entry < pageDatabaseEnd; ++entry)
        {
            auto type = PageDatabaseEntry::Type::Reserved;
            if ((entry->PhysicalAddress() >= start) && (entry->PhysicalAddress() < end))
            {
                type = PageDatabaseEntry::Type::InUse;
            }

            //
            // Initialize page database entry.
            //
            new (entry) PageDatabaseEntry(type, nullptr);
        }

        DbgPrintf("Page database %p-%p", pageDatabase, pageDatabaseEnd);
    }

    static void MapPageRange(void *address,
                             physaddr_t physical,
                             size_t size,
                             MemoryPermissions permissions)
    {
        auto pages = PagesInSpan(address, size);
        address = PageAlign(address);
        physical = PageAlign(physical);

        for (size_t i = 0; i < pages; ++i)
        {
            ReservePte(AddPtr(address, i * PageSize));
            MapPage(AddPtr(address, i * PageSize), physical + i * PageSize, permissions);
        }
    }

    static void AllocateTopLevelPageTable()
    {
        //
        // Allocate a new level 4 page table.
        //
        Pte level4(Pte::Type::Physical);
        level4.Global(true);
        level4.Permissions(MemoryPermissions::ReadWriteExecute);
        level4.PhysicalAddress(VirtualAddressToPhysical(KernelPageDirectory));

        //
        // Add self-map and hyperspace entries to the new page table.
        //
        {
            HyperspaceMapping level4Mapping(level4.PhysicalAddress(), MemoryPermissions::ReadWrite);
            Pte *level4pte = reinterpret_cast<Pte *>(level4Mapping.Address());
            level4pte[256] = level4;
            level4pte[510] = Initial4[510];
        }

        //
        // Switch current self-map to point to the new page table.
        //
        Initial4[256].Update(level4);
        InvalidateTlb();
    }

    void InitializeMemory()
    {
        //
        // Mark the page at address 0 as in-use, so that 0 can be used as an invalid physical address.
        //
        MarkPageRangeInUse(0, PageSize);

        //
        // Reserve two pages below 1 MB to use for AP startup. These addresses must match those used in
        // startup.S.
        //
        MarkPageRangeInUse(reinterpret_cast<physaddr_t>(StartApCode), 2 * PageSize);

        for (auto entry = pageDatabase; entry != pageDatabaseEnd; ++entry)
        {
            if (entry->Type() == PageDatabaseEntry::Type::Free)
            {
                freePageList.push_front(*entry);
            }
        }

        DbgPrintf("Free memory: %zu MB", freePageList.size() * PageSize / 0x100000);
        AllocateTopLevelPageTable();

        //
        // Iterate through the kernel segments and map the ranges with small pages and appropriate
        // permissions.
        //
        for (ElfW(Half) i = 0; i < KernelExecutable.Ehdr()->e_phnum; ++i)
        {
            auto phdr = KernelExecutable.Phdr(i);
            if (phdr->p_type == PT_LOAD)
            {
                MemoryPermissions permissions;
                if ((phdr->p_flags & (PF_W | PF_X)) == PF_W)
                {
                    permissions = MemoryPermissions::ReadWrite;
                }
                else if ((phdr->p_flags & (PF_W | PF_X)) == PF_X)
                {
                    permissions = MemoryPermissions::ReadExecute;
                }
                else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == PF_R)
                {
                    permissions = MemoryPermissions::Read;
                }
                else if ((phdr->p_flags & (PF_R | PF_W | PF_X)) == 0)
                {
                    continue;
                }
                else
                {
                    Panic("The Desktop kernel is corrupt");
                }

                MapPageRange(reinterpret_cast<void *>(phdr->p_vaddr),
                             phdr->p_paddr,
                             phdr->p_memsz,
                             permissions);
            }
        }

        //
        // Map the page database.
        //
        MapPageRange(pageDatabase,
                     VirtualAddressToPhysical(pageDatabase),
                     reinterpret_cast<uintptr_t>(pageDatabaseEnd) - reinterpret_cast<uintptr_t>(pageDatabase),
                     MemoryPermissions::ReadWrite);

        //
        // Map the framebuffer.
        //
        ReservePte(reinterpret_cast<void *>(0xffffffff800b8000));
        MapPage(reinterpret_cast<void *>(0xffffffff800b8000), 0xb8000, MemoryPermissions::ReadWrite);

        //
        // Start using the newly-constructed page tables.
        //
        SwitchPageTables(Initial4[256].PhysicalAddress());

        //
        // Identity map the AP startup pages.
        //
        MapPageRange(StartApCode,
                     reinterpret_cast<physaddr_t>(StartApCode),
                     2 * PageSize,
                     MemoryPermissions::ReadWrite);
    }

    void MarkPageRangeFree(physaddr_t address, size_t size)
    {
        //
        // Do not mark partial pages as available, in case part of the page is reserved for some other
        // use.
        //
        if (size < PageSize)
        {
            return;
        }

        auto start = AlignUp(address, PageSize);
        auto end = AlignDown(address + size, PageSize);

        DbgPrintf("Marking %llx-%llx free", start, end);

        for (auto i = start; i < end; i += PageSize)
        {
            auto entry = GetPageEntry(i);

            //
            // The page must exist in the memory map.
            //
            if (!entry)
            {
                Panic("The memory map provided by the boot loader is invalid");
            }
            else if (entry->Type() == PageDatabaseEntry::Type::InUse)
            {
                //
                // The page may have already been marked as in-use.
                //
                continue;
            }

            entry->Type(PageDatabaseEntry::Type::Free);
        }
    }

    void MarkPageRangeInUse(physaddr_t address, size_t size)
    {
        //
        // Ensure that the entirety of the pages involved are marked, even if the specified range
        // contains partial pages.
        //
        auto pages = PagesInSpan(address, size);
        address = PageAlign(address);

        DbgPrintf("Marking %llx-%llx in-use", address, address + pages * PageSize);

        for (auto i = address; i < address + pages * PageSize; i += PageSize)
        {
            auto entry = GetPageEntry(i);

            //
            // The page must exist in the memory map and not have already been marked in-use.
            //
            if (!entry || (entry->Type() != PageDatabaseEntry::Type::Free))
            {
                Panic("The memory map provided by the boot loader is invalid");
            }

            entry->Type(PageDatabaseEntry::Type::InUse);
        }
    }

    void *PhysicalAddressToVirtual(physaddr_t address)
    {
        //
        // Address must be within the first 1 GB of RAM.
        //
        assert(address < 0x40000000UL);
        return AddPtr(&__kernel_mapping_start, address);
    }
}
