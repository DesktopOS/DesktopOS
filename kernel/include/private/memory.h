/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Memory manager (private)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <internal/boot.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/runtime.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    class Pte;

    class PageDatabaseEntry : public boost::intrusive::slist_base_hook<>, private boost::noncopyable
    {
    public:
        enum class Type
        {
            Reserved,
            Free,
            InUse
        };

        PageDatabaseEntry(enum Type type, Pte *mappingPte);
        Pte *MappingPte();
        physaddr_t PhysicalAddress();
        enum Type Type();
        void Type(enum Type type);

    private:
        union
        {
            Pte *mappingPte;
            enum Type type : 3;
        };
    };


    typedef boost::intrusive::slist<PageDatabaseEntry> PageList;


    class Pte
    {
    public:
        enum class Type
        {
            Invalid,
            Physical
        };

        Pte();
        explicit Pte(enum Type type);
        void PhysicalAddress(physaddr_t address);
        void Update(Pte pte);
        void Writeable(bool writeable);

    private:        
        union
        {
            uint64_t asInt;
            uint64_t present : 1;
            uint64_t write : 1;
            uint64_t supervisor : 1;
            uint64_t writeThrough : 1;
            uint64_t cacheDisable : 1;
            uint64_t accessed : 1;
            uint64_t ignored : 1;
            uint64_t reserved : 1;
            uint64_t ignored2: 4;
            uint64_t pfn : 40;
            uint64_t ignored3: 11;
            uint64_t nx : 1;
        };
    } Packed(8);


    physaddr_t AllocatePage();
    void FreePage(physaddr_t address);
    PageDatabaseEntry *GetPageEntry(physaddr_t address);
    Pte *GetPte(void *address, int level);


    template <class T> T PageAlign(T address)
    {
        return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) & ~(PageSize - 1));
    }


    template <class T> size_t PagesInSpan(T address, size_t size)
    {
        return ((reinterpret_cast<uintptr_t>(address) & (PageSize - 1)) + size + PageSize - 1) / PageSize;
    }


    extern PageList freePageList;
    extern PageDatabaseEntry *pageDatabase;
    extern PageDatabaseEntry *pageDatabaseEnd;
}
