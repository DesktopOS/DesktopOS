/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager (private)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <bitset>
#include <cstdint>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <sys/mman.h>
#include <internal/boot.h>
#include <internal/io.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/runtime.h>
#include <muon/syncbase.h>
#include <muon/types.h>

namespace Desktop::Kernel
{
    class Pte;

    class HyperspaceMapping : private boost::noncopyable
    {
    public:
        HyperspaceMapping(physaddr_t address, MemoryPermissions permissions);
        ~HyperspaceMapping();
        void *Address();

    private:
        int m_index;
        InterruptProtection::Region m_ipr;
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
            Invalid = 0,
            Physical = 1,
            Reserved = 2
        };

        Pte();
        explicit Pte(enum Type type);
        void Cache(MemoryCache cache);
        void Global(bool global);
        bool Invalid();
        void Permissions(MemoryPermissions permissions);
        physaddr_t PhysicalAddress();
        void PhysicalAddress(physaddr_t address);
        bool Present();
        bool Reserved();
        void Update(Pte pte);

    private:
        union
        {
            struct
            {
                uint64_t m_present : 1;
                uint64_t m_write : 1;
                uint64_t m_user : 1;
                uint64_t m_wt : 1;
                uint64_t m_cd : 1;
                uint64_t m_accessed : 1;
                uint64_t m_dirty : 1;
                uint64_t m_pat : 1;
                uint64_t m_global : 1;
                uint64_t m_ignored : 3;
                uint64_t m_pfn : 40;
                uint64_t m_ignored2 : 7;
                uint64_t m_key : 4;
                uint64_t m_xd : 1;
            } Hardware;

            struct
            {
                uint64_t m_type : 2;
                uint64_t m_ignored : 62;
            } Software;

            uint64_t m_asInt;
        };
    } Packed(8);

    physaddr_t AllocatePage(bool zeroed);
    void FreePage(physaddr_t address);
    void FreePte(void *address);
    void FreePool(void *address, size_t size);
    void FreePage(physaddr_t address);
    void InvalidateLocalTlb();
    void InvalidateTlb(void *address = nullptr, void *process = nullptr);
    PageDatabaseEntry *GetPageEntry(physaddr_t address);
    Pte *GetPte(void *address, int level);
    void MapPage(void *address,
                 physaddr_t physical,
                 MemoryPermissions permissions,
                 MemoryCache cache = MemoryCache::WriteBack);

    void ReservePte(void *address);
    void SwitchPageTables(physaddr_t address);
    void UnmapPage(void *address, bool freePage);

    template <class T>
    T PageAlign(T address)
    {
        return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) & ~static_cast<uintptr_t>(PageSize - 1));
    }

    template <class T>
    size_t PagesInSpan(T address, size_t size)
    {
        return ((reinterpret_cast<uintptr_t>(address) & (PageSize - 1)) + size + PageSize - 1) / PageSize;
    }

    template <class T>
    T PageOffset(T address)
    {
        return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) & static_cast<uintptr_t>(PageSize - 1));
    }

    extern PageList freePageList;
    constexpr uintptr_t HyperspaceBase = 0xffffff0000000000;
    constexpr int HyperspacePagesPerProc = 64;
    extern Pte KernelPageDirectory[512];
    extern PageDatabaseEntry *pageDatabase;
    extern PageDatabaseEntry *pageDatabaseEnd;
}
