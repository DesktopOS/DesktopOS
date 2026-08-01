/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager (private)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <atomic>
#include <bitset>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cstdint>
#include <internal/boot.h>
#include <internal/io.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <muon/debug.h>
#include <muon/runtime.h>
#include <muon/syncbase.h>
#include <muon/types.h>
#include <sys/mman.h>

namespace Desktop::Kernel {
class Pte;

class HyperspaceMapping : private boost::noncopyable {
public:
  HyperspaceMapping(physaddr_t address, MemoryPermissions permissions);
  ~HyperspaceMapping();
  void *Address();

private:
  int m_index;
  InterruptProtection::Region m_ipr;
};

class PageDatabaseEntry : public boost::intrusive::slist_base_hook<>, private boost::noncopyable {
public:
  enum class Type { Reserved, Free, InUse };

  PageDatabaseEntry(enum Type type, Pte *mappingPte);
  Pte *MappingPte();
  physaddr_t PhysicalAddress();
  enum Type Type();
  void Type(enum Type type);

private:
  union {
    Pte *mappingPte;
    enum Type type : 3;
  };
};

typedef boost::intrusive::slist<PageDatabaseEntry> PageList;

class Pte {
public:
  //
  // The numeric values are load bearing. Bit 0 of a page table entry is the
  // hardware present bit, so only a type the hardware should walk may have it
  // set -- Physical is 1, and every software-only type must be even. The
  // software types deliberately occupy encodings the hardware never inspects,
  // because it stops at the present bit. Do not add an odd-valued type that is
  // not a real hardware mapping.
  //
  enum class Type { Invalid = 0, Physical = 1, Reserved = 2 };

  //
  // Important: the default constructor must not perform any initialization, as
  // it will be called early in boot to initialize the Pte arrays that represent
  // the top level page tables that are already in use.
  //
  Pte() {}

  //
  // Builds a complete entry in one expression. Attributes that are not part of
  // every mapping (Global) chain off the result:
  //
  //     Pte(Pte::Type::Physical, physical, permissions, cache).Global(true)
  //
  constexpr explicit Pte(enum Type type, physaddr_t address = 0,
                         MemoryPermissions permissions = MemoryPermissions::Read,
                         MemoryCache cache = MemoryCache::WriteBack)
      : m_asInt(0) {
    if (type != Type::Physical) {
      Software = {};
      Software.m_type = static_cast<uint64_t>(type);
      return;
    }

    Hardware = {};
    Hardware.m_present = 1;
    Hardware.m_xd = 1;
    PhysicalAddress(address);
    Permissions(permissions);
    Cache(cache);
  }

  constexpr Pte &Cache(MemoryCache cache) {
    assert(Present());

    switch (cache) {
    case MemoryCache::WriteBack:
      break;

    case MemoryCache::WriteThrough:
      Hardware.m_wt = 1;
      break;

    case MemoryCache::Uncacheable:
      Hardware.m_cd = 1;
      break;

    case MemoryCache::StrongUncacheable:
      Hardware.m_wt = 1;
      Hardware.m_cd = 1;
      break;

    case MemoryCache::WriteCombining:
      Hardware.m_pat = 1;
      break;
    }

    return *this;
  }

  constexpr Pte &Global(bool global) {
    assert(Present());
    Hardware.m_global = global;
    return *this;
  }

  constexpr bool Invalid() const { return Software.m_type == static_cast<uint64_t>(Type::Invalid); }

  constexpr Pte &Permissions(MemoryPermissions permissions) {
    assert(Present());
    assert(permissions != MemoryPermissions::NoAccess);

    Hardware.m_xd = (permissions != MemoryPermissions::ReadExecute) &&
                    (permissions != MemoryPermissions::ReadWriteExecute);

    Hardware.m_write = (permissions == MemoryPermissions::ReadWrite) ||
                       (permissions == MemoryPermissions::ReadWriteExecute);

    return *this;
  }

  constexpr physaddr_t PhysicalAddress() const {
    assert(Present());
    return Hardware.m_pfn * PageSize;
  }

  constexpr Pte &PhysicalAddress(physaddr_t address) {
    assert(Present());
    assert(address % PageSize == 0);
    Hardware.m_pfn = address / PageSize;
    return *this;
  }

  constexpr bool Present() const { return Hardware.m_present; }

  constexpr bool Reserved() const {
    return Software.m_type == static_cast<uint64_t>(Type::Reserved);
  }

  void Update(Pte pte);

private:
  union {
    struct {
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

    struct {
      uint64_t m_type : 2;
      uint64_t m_ignored : 62;
    } Software;

    uint64_t m_asInt;
  };
} Packed(8);

//
// The whole class is a view onto one hardware page table entry. Anything that
// changes the size silently corrupts every page table in the system.
//
static_assert(sizeof(Pte) == sizeof(uint64_t));

//
// Constant-evaluate the constructor, which is what lets boot build page tables
// at compile time rather than poking them from assembly. These also pin down
// the encoding: a hardware type must set the present bit, a software type must
// not, and the frame number has to survive a round trip.
//
static_assert(Pte(Pte::Type::Physical, 0x1000, MemoryPermissions::ReadWrite).Present());
static_assert(Pte(Pte::Type::Physical, 0x1000, MemoryPermissions::ReadWrite).PhysicalAddress() ==
              0x1000);
static_assert(Pte(Pte::Type::Reserved).Reserved());
static_assert(Pte(Pte::Type::Invalid).Invalid());
static_assert(!Pte(Pte::Type::Reserved).Invalid());

physaddr_t AllocatePage(bool zeroed);
void FreePage(physaddr_t address);
void FreePte(void *address);
void FreePool(void *address, size_t size);
void FreePage(physaddr_t address);
void InvalidateLocalTlb();
void InvalidateTlb(void *address = nullptr, void *process = nullptr);
PageDatabaseEntry *GetPageEntry(physaddr_t address);
Pte *GetPte(void *address, int level);
void MapPage(void *address, physaddr_t physical, MemoryPermissions permissions,
             MemoryCache cache = MemoryCache::WriteBack);

void ReservePte(void *address);
void SwitchPageTables(physaddr_t address);
void UnmapPage(void *address, bool freePage);

template <class T> T PageAlign(T address) {
  return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) &
                             ~static_cast<uintptr_t>(PageSize - 1));
}

template <class T> size_t PagesInSpan(T address, size_t size) {
  return ((reinterpret_cast<uintptr_t>(address) & (PageSize - 1)) + size + PageSize - 1) / PageSize;
}

template <class T> T PageOffset(T address) {
  return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) &
                             static_cast<uintptr_t>(PageSize - 1));
}

extern PageList freePageList;
constexpr uintptr_t HyperspaceBase = 0xffffff0000000000;
constexpr int HyperspacePagesPerProc = 64;
extern Pte KernelPageDirectory[512];
extern PageDatabaseEntry *pageDatabase;
extern PageDatabaseEntry *pageDatabaseEnd;
} // namespace Desktop::Kernel
