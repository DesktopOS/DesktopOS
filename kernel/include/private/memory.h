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
#include <boost/intrusive/slist.hpp>
#include <internal/boot.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/runtime.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    struct Pte;

    class PageDatabaseEntry : public boost::intrusive::slist_base_hook<>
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


    struct Pte
    {
        uint64_t Present : 1;
        uint64_t Write : 1;
        uint64_t Supervisor : 1;
        uint64_t WriteThrough : 1;
        uint64_t CacheDisable : 1;
        uint64_t Accessed : 1;
        uint64_t Ignored : 1;
        uint64_t Reserved : 1;
        uint64_t Ignored2: 4;
        uint64_t Pfn : 40;
        uint64_t Ignored3: 11;
        uint64_t Nx : 1;
    } Packed(8);


    PageDatabaseEntry *GetPageEntry(physaddr_t physicalAddress);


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
