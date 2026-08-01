/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager (private)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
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

namespace desktop::kernel {
class Pte;

class HyperspaceMapping : private boost::noncopyable {
public:
  HyperspaceMapping(physaddr_t address, MemoryPermissions permissions);
  ~HyperspaceMapping();
  void *address();

private:
  int m_index;
  InterruptProtection::Region m_ipr;
};

class PageDatabaseEntry : public boost::intrusive::slist_base_hook<>, private boost::noncopyable {
public:
  enum class Type { kReserved, kFree, kInUse };

  PageDatabaseEntry(enum Type type, Pte *mappingPte);
  Pte *mappingPte();
  physaddr_t physicalAddress();
  enum Type type();
  void type(enum Type type);

private:
  union {
    Pte *mappingPte_;
    enum Type type_ : 3;
  };
};

typedef boost::intrusive::slist<PageDatabaseEntry> PageList;

class Pte {
public:
  //
  // The numeric values are load bearing. Bit 0 of a page table entry is the
  // hardware present bit, so only a type the hardware should walk may have it
  // set -- kPhysical is 1, and every software-only type must be even. The
  // software types deliberately occupy encodings the hardware never inspects,
  // because it stops at the present bit. Do not add an odd-valued type that is
  // not a real hardware mapping.
  //
  enum class Type { kInvalid = 0, kPhysical = 1, kReserved = 2 };

  //
  // Produces an invalid entry, and is constexpr so that the page table arrays
  // boot fills from assembly can be declared constinit. That matters: those
  // arrays are written before any C++ runs, so a dynamic initializer would run
  // afterwards from .init_array and wipe live page tables. This constructor
  // used to be deliberately empty to avoid exactly that, which worked only for
  // as long as nobody gave the class a real one. constinit turns that standing
  // hazard into a compile error instead of a comment.
  //
  constexpr Pte() : m_asInt(0) {}

  //
  // Builds a complete entry in one expression. Attributes that are not part of
  // every mapping (Global) chain off the result:
  //
  //     Pte(Pte::Type::kPhysical, physical, permissions, cache).global(true)
  //
  // The parameters are named perm and cacheType rather than permissions and
  // cache because the setters they feed carry those names, and a parameter
  // would hide the member function it is trying to call.
  constexpr explicit Pte(enum Type type, physaddr_t address = 0,
                         MemoryPermissions perm = MemoryPermissions::kRead,
                         MemoryCache cacheType = MemoryCache::kWriteBack)
      : m_asInt(0) {
    if (type != Type::kPhysical) {
      Software = {};
      Software.m_type = static_cast<uint64_t>(type);
      return;
    }

    Hardware = {};
    Hardware.m_present = 1;
    Hardware.m_xd = 1;
    physicalAddress(address);
    permissions(perm);
    cache(cacheType);
  }

  //
  // A level 3 entry that maps kLargePageSize bytes directly rather than pointing
  // at a level 2 table.
  //
  // The page size bit is bit 7, which in a leaf entry is PAT. That aliasing is
  // why this is a named factory rather than another Type: the two meanings of
  // the bit cannot coexist, so a large page cannot express kWriteCombining, and
  // cache() has no way to tell which kind of entry it is looking at. Callers
  // that need a write-combining large mapping have to build a level 2 table.
  //
  static constexpr Pte largePage(physaddr_t address, MemoryPermissions permissions,
                                 MemoryCache cache = MemoryCache::kWriteBack) {
    assert(address % kLargePageSize == 0);
    assert(cache != MemoryCache::kWriteCombining);

    Pte pte(Type::kPhysical, 0, permissions, cache);
    pte.Hardware.m_pfn = address / kPageSize;
    pte.Hardware.m_pat = 1;
    return pte;
  }

  constexpr Pte &cache(MemoryCache cache) {
    assert(present());

    switch (cache) {
    case MemoryCache::kWriteBack:
      break;

    case MemoryCache::kWriteThrough:
      Hardware.m_wt = 1;
      break;

    case MemoryCache::kUncacheable:
      Hardware.m_cd = 1;
      break;

    case MemoryCache::kStrongUncacheable:
      Hardware.m_wt = 1;
      Hardware.m_cd = 1;
      break;

    case MemoryCache::kWriteCombining:
      Hardware.m_pat = 1;
      break;
    }

    return *this;
  }

  constexpr Pte &global(bool global) {
    assert(present());
    Hardware.m_global = global;
    return *this;
  }

  constexpr bool invalid() const {
    return Software.m_type == static_cast<uint64_t>(Type::kInvalid);
  }

  constexpr Pte &permissions(MemoryPermissions permissions) {
    assert(present());
    assert(permissions != MemoryPermissions::kNoAccess);

    Hardware.m_xd = (permissions != MemoryPermissions::kReadExecute) &&
                    (permissions != MemoryPermissions::kReadWriteExecute);

    Hardware.m_write = (permissions == MemoryPermissions::kReadWrite) ||
                       (permissions == MemoryPermissions::kReadWriteExecute);

    return *this;
  }

  constexpr physaddr_t physicalAddress() const {
    assert(present());
    return Hardware.m_pfn * kPageSize;
  }

  constexpr Pte &physicalAddress(physaddr_t address) {
    assert(present());
    assert(address % kPageSize == 0);
    Hardware.m_pfn = address / kPageSize;
    return *this;
  }

  constexpr bool present() const { return Hardware.m_present; }

  constexpr bool reserved() const {
    return Software.m_type == static_cast<uint64_t>(Type::kReserved);
  }

  void update(Pte pte);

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
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).present());
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).physicalAddress() ==
              0x1000);
static_assert(Pte(Pte::Type::kReserved).reserved());
static_assert(Pte(Pte::Type::kInvalid).invalid());
static_assert(!Pte(Pte::Type::kReserved).invalid());

physaddr_t allocatePage(bool zeroed);
void freePage(physaddr_t address);
void freePte(void *address);
void freePool(void *address, size_t size);
void freePage(physaddr_t address);
void invalidateLocalTlb();
void invalidateTlb(void *address = nullptr, void *process = nullptr);
PageDatabaseEntry *getPageEntry(physaddr_t address);
Pte *getPte(void *address, int level);
void mapPage(void *address, physaddr_t physical, MemoryPermissions permissions,
             MemoryCache cache = MemoryCache::kWriteBack);

void reservePte(void *address);
void switchPageTables(physaddr_t address);
void unmapPage(void *address, bool freePage);

template <class T> T pageAlign(T address) {
  return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) &
                             ~static_cast<uintptr_t>(kPageSize - 1));
}

template <class T> size_t pagesInSpan(T address, size_t size) {
  return ((reinterpret_cast<uintptr_t>(address) & (kPageSize - 1)) + size + kPageSize - 1) /
         kPageSize;
}

template <class T> T pageOffset(T address) {
  return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) &
                             static_cast<uintptr_t>(kPageSize - 1));
}

extern PageList freePageList;
constexpr uintptr_t kHyperspaceBase = 0xffffff0000000000;
constexpr int kHyperspacePagesPerProc = 64;
extern Pte KernelPageDirectory[512];
extern PageDatabaseEntry *pageDatabase;
extern PageDatabaseEntry *pageDatabaseEnd;
} // namespace desktop::kernel
