/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Paging support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace Desktop::Kernel
{

    Pte Hyperspace1[512] Aligned(PageSize);
    Pte Hyperspace2[512] Aligned(PageSize);
    Pte Hyperspace3[512] Aligned(PageSize);
    Pte KernelPageDirectory[512] Aligned(PageSize);
    static constexpr int TlbFlushThreshold = 33;

    static void InvalidateTlbAddressIpiWorker(void *address)
    {
        asm volatile("invlpg (%0)" ::"r"(address));
    }

    static void InvalidateTlbGlobalIpiWorker(void *context)
    {
        asm volatile("mov %%cr4, %%rax; andq $~0x80, %%rax; mov %%rax, %%cr4; orq $0x80, %%rax; mov %%rax, %%cr4" ::: "rax");

        //
        // Now that the entire TLB has been flushed, any page currently free in the hyperspace bitmap is
        // also flushed.
        //
        CurrentPcb()->HyperspaceFlushed.store(CurrentPcb()->HyperspaceFree);
    }

    void FreePte(void *address)
    {
        auto pte = GetPte(address, 1);
        assert(pte->Reserved());

        Pte temp(Pte::Type::Invalid);
        pte->Update(temp);
    }

    Pte *GetPte(void *address, int level)
    {
        const uintptr_t addr = reinterpret_cast<uintptr_t>(address);
        constexpr uintptr_t offset1 = 0xffff800000000000;
        constexpr uintptr_t offset2 = offset1 + 0x4000000000;
        constexpr uintptr_t offset3 = offset2 + 0x20000000;
        constexpr uintptr_t offset4 = offset3 + 0x100000;
        constexpr uintptr_t mask4 = 0xff8;
        constexpr uintptr_t mask3 = mask4 + 0x1ff000;
        constexpr uintptr_t mask2 = mask3 + 0x3fe00000;
        constexpr uintptr_t mask1 = mask2 + 0x7fc0000000;

        switch (level)
        {
        case 4:
            return reinterpret_cast<Pte *>(offset4 + ((addr >> 36) & mask4));

        case 3:
            return reinterpret_cast<Pte *>(offset3 + ((addr >> 27) & mask3));

        case 2:
            return reinterpret_cast<Pte *>(offset2 + ((addr >> 18) & mask2));

        case 1:
            return reinterpret_cast<Pte *>(offset1 + ((addr >> 9) & mask1));

        default:
            assert(false);
            return nullptr;
        }
    }

    void InvalidateLocalTlb()
    {
        //
        // Reload cr3 on the current processor. This does not invalidate global pages, but does
        // invalidate hyperspace pages (which are not global).
        //
        asm volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax");
        CurrentPcb()->HyperspaceFlushed.store(CurrentPcb()->HyperspaceFree);
    }

    void InvalidateTlb(void *address, void *process)
    {
        if (ProcessorCount() == 0)
        {
            asm volatile("mov %%cr4, %%rax; andq $~0x80, %%rax; mov %%rax, %%cr4; orq $0x80, %%rax; mov %%rax, %%cr4" ::: "rax");
            return;
        }

        if (process)
        {
            asm volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax");
            assert(false);
        }
        else if (address)
        {
            IpiCall(InvalidateTlbAddressIpiWorker, address);
        }
        else
        {
            IpiCall(InvalidateTlbGlobalIpiWorker);
        }
    }

    void MapPage(void *address, physaddr_t physical, MemoryPermissions permissions, MemoryCache cache)
    {
        auto pte = GetPte(address, 1);
        assert(pte->Reserved());

        Pte temp(Pte::Type::Physical);
        temp.Cache(cache);
        temp.Global(true);
        temp.Permissions(permissions);
        temp.PhysicalAddress(physical);
        pte->Update(temp);
    }

    void PageFaultHandler(TrapFrame *frame)
    {
        Panic("Page fault", frame);
    }

    void ProtectPages(void *start, size_t size, MemoryPermissions permissions)
    {
        auto pages = PagesInSpan(start, size);

        for (size_t i = 0; i < pages; ++i)
        {
            auto pte = GetPte(AddPtr(start, i * PageSize), 1);
            assert(pte->Present());

            Pte temp = *pte;
            temp.Permissions(permissions);
            pte->Update(temp);

            if (pages <= TlbFlushThreshold)
            {
                InvalidateTlb(AddPtr(start, i * PageSize));
            }
        }

        if (pages > TlbFlushThreshold)
        {
            InvalidateTlb();
        }
    }

    void ReservePte(void *address)
    {
        for (int i = 4; i >= 2; --i)
        {
            auto pte = GetPte(address, i);
            if (pte->Present())
            {
                continue;
            }

            Pte temp(Pte::Type::Physical);
            temp.Global(true);
            temp.Permissions(MemoryPermissions::ReadWriteExecute);
            temp.PhysicalAddress(AllocatePage(true));
            pte->Update(temp);
        }

        Pte temp(Pte::Type::Reserved);
        auto pte = GetPte(address, 1);
        assert(pte->Invalid());
        pte->Update(temp);
    }

    void SwitchPageTables(physaddr_t address)
    {
        asm volatile("mov %0, %%rax; mov %%rax, %%cr3" ::"r"(address) : "rax");
    }

    void UnmapPage(void *address, bool freePage)
    {
        auto pte = GetPte(address, 1);
        assert(pte->Present() || pte->Reserved());

        if (!pte->Present())
        {
            freePage = false;
        }

        Pte temp(Pte::Type::Reserved);
        auto physical = pte->PhysicalAddress();
        pte->Update(temp);

        InvalidateTlb(address);

        if (freePage)
        {
            FreePage(physical);
        }
    }
}
