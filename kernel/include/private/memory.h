/**********************************************************
*   Muon Operating System
*   Copyright (C) Andrew Harper
*
*   Memory manager (private)
*   Muon Kernel Core Component
**********************************************************/
#pragma once
#include <algorithm>
#include <bitset>
#include <cstdint>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <sys/mman.h>
#include <internal/boot.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/runtime.h>
#include <muon/sync.h>
#include <muon/types.h>

namespace Muon::Kernel
{
    class Pte;

    class HyperspaceMapping : private boost::noncopyable
    {
    public:
        HyperspaceMapping(physaddr_t address, MemoryPermissions permissions);
        ~HyperspaceMapping();
        void *Address();
    };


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
        void Cache(MemoryCache cache);
        void Global(bool global);
        void Permissions(MemoryPermissions permissions);
        physaddr_t PhysicalAddress();
        void PhysicalAddress(physaddr_t address);
        bool Present();
        void Update(Pte pte);

    private:        
        union
        {
            struct
            {
                uint64_t present : 1;
                uint64_t write : 1;
                uint64_t user : 1;
                uint64_t writeThrough : 1;
                uint64_t cacheDisable : 1;
                uint64_t accessed : 1;
                uint64_t dirty : 1;
                uint64_t pat : 1;
                uint64_t global : 1;
                uint64_t ignored: 3;
                uint64_t pfn : 40;
                uint64_t ignored2: 7;
                uint64_t key : 4;
                uint64_t xd : 1;
            };

            uint64_t asInt;
        };
    } Packed(8);


    physaddr_t AllocatePage(bool zeroed);
    void FreePage(physaddr_t address);
    void FreePte(void *address, bool freePage);
    void FreePool(void *address, size_t size);
    void FreePage(physaddr_t address);
    void InvalidateTlb(void *address = nullptr, void *process = nullptr);
    PageDatabaseEntry *GetPageEntry(physaddr_t address);
    Pte *GetPte(void *address, int level);
    void MapPage(void *address,
                 physaddr_t physical,
                 MemoryPermissions permissions,
                 MemoryCache cache = MemoryCache::WriteBack);

    void ReservePte(void *address);
    void SwitchPageTables(physaddr_t address);


    template <class T> T PageAlign(T address)
    {
        return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) & ~static_cast<uintptr_t>(PageSize - 1));
    }


    template <class T> size_t PagesInSpan(T address, size_t size)
    {
        return ((reinterpret_cast<uintptr_t>(address) & (PageSize - 1)) + size + PageSize - 1) / PageSize;
    }


    extern PageList freePageList;
    extern PageDatabaseEntry *pageDatabase;
    extern PageDatabaseEntry *pageDatabaseEnd;
}
