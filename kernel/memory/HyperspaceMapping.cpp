/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Hyperspace mapping
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

namespace Desktop::Kernel
{

    HyperspaceMapping::HyperspaceMapping(physaddr_t address, MemoryPermissions permissions)
        : m_ipr(Irql::Dispatch)
    {
        Pte *pte;

        //
        // During early boot, there is no PCB.
        //
        if (ProcessorCount() == 0)
        {
            pte = GetPte(reinterpret_cast<void *>(HyperspaceBase), 1);
        }
        else
        {
            ProcessorControlBlock *pcb = CurrentPcb();
            auto base = HyperspaceBase + pcb->Number * HyperspacePagesPerProc * PageSize;

            //
            // If there are no flushed pages available, flush the TLB.
            //
            if (!pcb->HyperspaceFlushed)
            {
                if (!pcb->HyperspaceFree)
                {
                    throw OutOfMemoryException();
                }

                //
                // TLB flush-entire sets the hyperspace flushed bitmap to match the free bitmap.
                //
                InvalidateLocalTlb();
            }

            //
            // Get a PTE for the first page that has already been flushed.
            //
            m_index = __builtin_ctzl(pcb->HyperspaceFlushed);
            pte = GetPte(reinterpret_cast<void *>(base + m_index * PageSize), 1);
            pcb->HyperspaceFlushed.fetch_xor(1L << m_index);
        }

        assert(!pte->Present());

        Pte temp(Pte::Type::Physical);
        temp.Permissions(permissions);
        temp.PhysicalAddress(address);
        pte->Update(temp);
    }

    HyperspaceMapping::~HyperspaceMapping()
    {
        if (ProcessorCount() == 0)
        {
            auto pte = GetPte(reinterpret_cast<void *>(HyperspaceBase), 1);
            assert(pte->Present());
            Pte temp(Pte::Type::Invalid);
            pte->Update(temp);
            InvalidateTlb(reinterpret_cast<void *>(HyperspaceBase));
            return;
        }

        ProcessorControlBlock *pcb = CurrentPcb();
        auto base = HyperspaceBase + (pcb->Number * HyperspacePagesPerProc + m_index) * PageSize;

        auto pte = GetPte(reinterpret_cast<void *>(base), 1);
        assert(pte->Present());

        Pte temp(Pte::Type::Reserved);
        pte->Update(temp);
        CurrentPcb()->HyperspaceFree.fetch_or(1L << m_index, std::memory_order_release);
    }

    void *HyperspaceMapping::Address()
    {
        if (ProcessorCount() == 0)
        {
            return reinterpret_cast<void *>(HyperspaceBase);
        }

        return reinterpret_cast<void *>(
            HyperspaceBase + (CurrentPcb()->Number * HyperspacePagesPerProc + m_index) * PageSize);
    }
}
